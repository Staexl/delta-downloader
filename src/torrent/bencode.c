/* Bounded bencode decoder. Input is untrusted: depth, node count, integer and string lengths are all checked. */
#include "tor_internal.h"

#define BE_FAIL ((size_t)-1)

typedef struct {
    const uint8_t *data;
    size_t length;
    size_t nodes_left;
} BeContext;

static size_t parse_value(BeContext *ctx, size_t position, int depth, BeNode *node);

void be_release(BeNode *node)
{
    if (node == NULL) {
        return;
    }
    if (node->items != NULL) {
        for (size_t i = 0; i < node->item_count; i++) {
            be_release(&node->items[i]);
        }
        free(node->items);
    }
    memset(node, 0, sizeof(*node));
}

static int append_item(BeNode *parent, const BeNode *child)
{
    if (parent->item_count == parent->item_capacity) {
        size_t new_capacity = parent->item_capacity == 0 ? 8 : parent->item_capacity * 2;
        if (new_capacity > SIZE_MAX / sizeof(BeNode)) {
            return 0;
        }
        BeNode *grown = (BeNode *)realloc(parent->items, new_capacity * sizeof(BeNode));
        if (grown == NULL) {
            return 0;
        }
        parent->items = grown;
        parent->item_capacity = new_capacity;
    }
    parent->items[parent->item_count++] = *child;
    return 1;
}

static size_t parse_integer(BeContext *ctx, size_t position, BeNode *node)
{
    size_t cursor = position + 1;          /* skip 'i' */
    int negative = 0;
    if (cursor < ctx->length && ctx->data[cursor] == '-') {
        negative = 1;
        cursor++;
    }
    size_t digits_start = cursor;
    uint64_t magnitude = 0;
    while (cursor < ctx->length && ctx->data[cursor] >= '0' && ctx->data[cursor] <= '9') {
        unsigned digit = (unsigned)(ctx->data[cursor] - '0');
        if (magnitude > (UINT64_MAX - digit) / 10) {
            return BE_FAIL;
        }
        magnitude = magnitude * 10 + digit;
        cursor++;
    }
    size_t digit_count = cursor - digits_start;
    if (digit_count == 0 || cursor >= ctx->length || ctx->data[cursor] != 'e') {
        return BE_FAIL;
    }
    if (digit_count > 1 && ctx->data[digits_start] == '0') {
        return BE_FAIL;                    /* leading zero */
    }
    if (negative && magnitude == 0) {
        return BE_FAIL;                    /* "-0" */
    }
    if (negative) {
        if (magnitude > (uint64_t)INT64_MAX + 1u) {
            return BE_FAIL;
        }
        node->number = magnitude == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)magnitude;
    } else {
        if (magnitude > (uint64_t)INT64_MAX) {
            return BE_FAIL;
        }
        node->number = (int64_t)magnitude;
    }
    node->type = BE_INT;
    return cursor + 1;
}

static size_t parse_string(BeContext *ctx, size_t position, BeNode *node)
{
    size_t cursor = position;
    uint64_t length = 0;
    size_t digit_count = 0;
    while (cursor < ctx->length && ctx->data[cursor] >= '0' && ctx->data[cursor] <= '9') {
        length = length * 10 + (uint64_t)(ctx->data[cursor] - '0');
        if (length > ctx->length) {
            return BE_FAIL;                /* longer than the whole input; also stops overflow */
        }
        cursor++;
        digit_count++;
    }
    if (digit_count == 0 || cursor >= ctx->length || ctx->data[cursor] != ':') {
        return BE_FAIL;
    }
    if (digit_count > 1 && ctx->data[position] == '0') {
        return BE_FAIL;
    }
    cursor++;
    if (length > ctx->length - cursor) {
        return BE_FAIL;
    }
    node->type = BE_STR;
    node->text = ctx->data + cursor;
    node->text_length = (size_t)length;
    return cursor + (size_t)length;
}

static size_t parse_container(BeContext *ctx, size_t position, int depth, BeNode *node, int is_dict)
{
    size_t cursor = position + 1;
    node->type = is_dict ? BE_DICT : BE_LIST;
    for (;;) {
        if (cursor >= ctx->length) {
            return BE_FAIL;
        }
        if (ctx->data[cursor] == 'e') {
            return cursor + 1;
        }
        if (is_dict) {
            BeNode key;
            memset(&key, 0, sizeof(key));
            if (ctx->data[cursor] < '0' || ctx->data[cursor] > '9') {
                return BE_FAIL;            /* dictionary keys must be strings */
            }
            size_t after_key = parse_value(ctx, cursor, depth + 1, &key);
            if (after_key == BE_FAIL) {
                return BE_FAIL;
            }
            if (!append_item(node, &key)) {
                be_release(&key);
                return BE_FAIL;
            }
            cursor = after_key;
            if (cursor >= ctx->length) {
                return BE_FAIL;
            }
        }
        BeNode value;
        memset(&value, 0, sizeof(value));
        size_t after_value = parse_value(ctx, cursor, depth + 1, &value);
        if (after_value == BE_FAIL) {
            return BE_FAIL;
        }
        if (!append_item(node, &value)) {
            be_release(&value);
            return BE_FAIL;
        }
        cursor = after_value;
    }
}

static size_t parse_value(BeContext *ctx, size_t position, int depth, BeNode *node)
{
    if (depth > BE_MAX_DEPTH || position >= ctx->length || ctx->nodes_left == 0) {
        return BE_FAIL;
    }
    ctx->nodes_left--;
    uint8_t lead = ctx->data[position];
    size_t end;
    if (lead == 'i') {
        end = parse_integer(ctx, position, node);
    } else if (lead >= '0' && lead <= '9') {
        end = parse_string(ctx, position, node);
    } else if (lead == 'l') {
        end = parse_container(ctx, position, depth, node, 0);
    } else if (lead == 'd') {
        end = parse_container(ctx, position, depth, node, 1);
    } else {
        end = BE_FAIL;
    }
    if (end == BE_FAIL) {
        be_release(node);                  /* children appended so far are freed */
        return BE_FAIL;
    }
    node->raw = ctx->data + position;
    node->raw_length = end - position;
    return end;
}

int be_decode(const uint8_t *data, size_t length, BeNode *root, size_t *consumed)
{
    memset(root, 0, sizeof(*root));
    if (data == NULL || length == 0) {
        return 0;
    }
    BeContext ctx;
    ctx.data = data;
    ctx.length = length;
    ctx.nodes_left = BE_MAX_NODES;
    size_t end = parse_value(&ctx, 0, 0, root);
    if (end == BE_FAIL) {
        memset(root, 0, sizeof(*root));
        return 0;
    }
    if (consumed != NULL) {
        *consumed = end;
    }
    return 1;
}

const BeNode *be_get(const BeNode *dict, const char *key)
{
    if (dict == NULL || dict->type != BE_DICT) {
        return NULL;
    }
    size_t key_length = strlen(key);
    for (size_t i = 0; i + 1 < dict->item_count; i += 2) {
        const BeNode *name = &dict->items[i];
        if (name->text_length == key_length && memcmp(name->text, key, key_length) == 0) {
            return &dict->items[i + 1];
        }
    }
    return NULL;
}

const BeNode *be_get_type(const BeNode *dict, const char *key, int type)
{
    const BeNode *node = be_get(dict, key);
    if (node != NULL && node->type == type) {
        return node;
    }
    return NULL;
}

int be_get_int(const BeNode *dict, const char *key, int64_t *value)
{
    const BeNode *node = be_get_type(dict, key, BE_INT);
    if (node == NULL) {
        return 0;
    }
    *value = node->number;
    return 1;
}
