#ifndef DD_OPEN_ARGUMENT_H
#define DD_OPEN_ARGUMENT_H
#include <wchar.h>
#include <stddef.h>

/* "--open" launch mode for Windows protocol and file handlers, registered as: "<exe>" --open "%1".
   Windows pastes the raw link into the command line, so a link holding a double quote could close the
   quoted argument and add options. This mode therefore ignores argv: it takes the link from the raw
   command line, and rejects any link that still holds a quote or control character after one pair of
   surrounding quotes is removed.
   Returns 1 and the link in out, or 0 for a command line that is not in this mode or has an unsafe link. */
static int open_argument_parse(const wchar_t *line, wchar_t *out, size_t cap) {
    const wchar_t *p = line;
    if (!line || !out || !cap) return 0;
    out[0] = 0;
    /* program name: quoted, or up to the first whitespace */
    if (*p == L'"') { p++; while (*p && *p != L'"') p++; if (*p) p++; }
    else while (*p && *p != L' ' && *p != L'\t') p++;
    while (*p == L' ' || *p == L'\t') p++;
    if (wcsncmp(p, L"--open", 6)) return 0;
    p += 6;
    if (*p && *p != L' ' && *p != L'\t') return 0;
    while (*p == L' ' || *p == L'\t') p++;
    const wchar_t *end = p + wcslen(p);
    while (end > p && (end[-1] == L' ' || end[-1] == L'\t' || end[-1] == L'\r' || end[-1] == L'\n')) end--;
    if (end - p >= 2 && *p == L'"' && end[-1] == L'"') { p++; end--; }
    size_t length = (size_t)(end - p);
    if (!length || length >= 4096 || length >= cap) return 0;
    for (const wchar_t *c = p; c < end; ++c) if (*c < 0x20 || *c == 0x7f || *c == L'"') return 0;
    wmemcpy(out, p, length);
    out[length] = 0;
    return 1;
}
#endif
