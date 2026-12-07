/* Requests from the browser extension: native-messaging protocol v2 (docs\GRABBERS_2.1.md section 1).
 * One validator for both sides: the native-messaging host checks the frame it reads, and the window that
 * receives the request (WM_COPYDATA 'DDLR') checks it again with the same rules. */
#ifndef DD_REQUEST_H
#define DD_REQUEST_H
#include "delta.h"
#include "json.h"

#define DD_REQUEST_FRAME_MAX 262144          /* bytes of UTF-8 JSON in one native message */
#define DD_REQUEST_COPY_MAX (1024 * 1024)    /* bytes of UTF-16 JSON in one WM_COPYDATA hand-off */
#define DD_REQUEST_COPYDATA 0x44444C52       /* 'DDLR': dwData of the WM_COPYDATA hand-off */
#define DD_REQUEST_MAX_COOKIES 300
#define DD_TORRENT_FILE_MAX (8u * 1024u * 1024u)

/* What the window answers to a hand-off; the host turns it into the reply code. NEEDS_FFMPEG (2.2): an MP3 was
 * asked for and ffmpeg is missing (reply code needs-tool, with the ffmpeg command). */
enum { DD_REQUEST_ADDED = 1, DD_REQUEST_REFUSED = 2, DD_REQUEST_INVALID = 3, DD_REQUEST_NEEDS_TOOL = 4, DD_REQUEST_NEEDS_FFMPEG = 5 };

typedef enum { DD_ACTION_ADD, DD_ACTION_PING } DDRequestAction;
typedef enum { DD_REQUEST_AUTO, DD_REQUEST_HLS, DD_REQUEST_PAGE, DD_REQUEST_TORRENT_FILE } DDRequestKind;
typedef enum {
    DD_SOURCE_MENU, DD_SOURCE_POPUP, DD_SOURCE_CAPTURE, DD_SOURCE_MEDIA, DD_SOURCE_OVERLAY, DD_SOURCE_MAGNET_CLICK
} DDRequestSource;

typedef struct {
    int version;                        /* 1: the 2.0 extension's {"url": ...}; 2: every member below */
    DDRequestAction action;
    DDRequestKind kind;
    DDRequestSource source;
    const wchar_t *url;                 /* strings point into `tree`; NULL when absent */
    const wchar_t *referrer, *user_agent, *filename, *title;
    double size;                        /* expected bytes, informational; -1 when absent */
    int format;                         /* DD_FORMAT_*, DD_FORMAT_BEST when absent; used by kinds hls and page only */
    DDCookie *cookies;                  /* cookie_count entries; their strings also point into `tree` */
    int cookie_count;
    JsonValue *tree;
} DDRequest;

/* Validates one request. The UTF-8 form takes the frame body (1 to DD_REQUEST_FRAME_MAX bytes); the UTF-16 form
 * takes NUL-terminated text. Both return 1 and fill request (release it with request_free) when every rule holds,
 * and 0 otherwise (request is then empty). */
int request_parse_utf8(const char *bytes, size_t length, DDRequest *request);
int request_parse(const wchar_t *text, DDRequest *request);
void request_free(DDRequest *request);

/* The validated request as UTF-16 JSON with known members only (heap string, release with free). */
wchar_t *request_serialize(const DDRequest *request);

/* Browser options of an add for dd_add_ex (referrer, user agent, name, title, cookies, rename_if_exists).
 * The pointers stay valid as long as request does. A protocol-1 request has none (2.0 behaviour). */
void request_add_options(const DDRequest *request, DDAddOptions *options);

/* Formats (2.2): "best", "2160p", "1440p", "1080p", "720p", "480p", "360p", "mp3" in DDFormat order.
 * request_format_parse returns the DD_FORMAT_* value or -1; request_format_name returns NULL for a value out of
 * range; request_format_height is the tallest picture wanted, 0 for best and mp3. */
int request_format_parse(const wchar_t *text);
const wchar_t *request_format_name(int format);
int request_format_height(int format);

/* Rules shared with the engine, which checks saved browser options with them again. */
int request_web_url(const wchar_t *url);         /* http(s), parses, has a host, no user name or password */
int request_user_agent_ok(const wchar_t *text);  /* 1-1024 printable ASCII characters */
int request_cookie_ok(const DDCookie *cookie);

#endif
