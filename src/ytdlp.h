/* Delta Downloader — page videos through yt-dlp (contract section 4.2).
 *
 * Self-contained C11 / Win32 module: tool lookup and version, argument building with correct Windows
 * quoting, the Netscape cookies file, the process runner (Job object, output read on the calling
 * thread) and the output parser. ytdlp_download ties them together for one run of one media job; the
 * engine supplies update and cancel callbacks only.
 *
 * Threading: every function may be called from any thread. ytdlp_run and ytdlp_download block the
 * calling thread (the job's worker thread) and call the callbacks on it. */
#ifndef DD_YTDLP_H
#define DD_YTDLP_H
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#define YT_PATH_LEN 1024
#define YT_URL_LEN 4096
#define YT_VERSION_LEN 64
#define YT_TITLE_LEN 301                /* 300 characters */
#define YT_ERROR_LEN 301                /* 300 characters */
#define YT_MESSAGE_LEN 512
#define YT_MAX_ARGS 64
#define YT_LINE_MAX 16384               /* longer output lines are cut */
#define YT_COMMAND_MAX 32767            /* CreateProcessW limit, terminating NUL included */

enum { YT_TOOL_YTDLP, YT_TOOL_FFMPEG, YT_TOOL_DENO, YT_TOOL_NODE };

/* Finds yt-dlp.exe, ffmpeg.exe, deno.exe or node.exe, in this order: DELTA_YTDLP / DELTA_FFMPEG / DELTA_DENO /
 * DELTA_NODE (when set, that file and nothing else), the absolute folders in PATH,
 * %LOCALAPPDATA%\Microsoft\WinGet\Links\, then %LOCALAPPDATA%\Microsoft\WinGet\Packages\*\ (ffmpeg also
 * Packages\*\*\bin\), folders in name order. Reads the environment on every call. Returns 1 with the full path. */
int ytdlp_find(int tool, wchar_t *path, size_t count);
/* The JavaScript runtime yt-dlp needs for YouTube's signed formats, as "deno:<path>" (yt-dlp's default) or
 * "node:<path>"; "" with 0 when neither is installed. Without one, YouTube serves only images to signed-in
 * clients, so the caller then leaves the browser cookies out for YouTube links (ytdlp_is_youtube). */
int ytdlp_js_runtime(wchar_t *out, size_t count);
/* 1 when the link's host is YouTube (youtube.com and its subdomains, youtu.be, youtube-nocookie.com). */
int ytdlp_is_youtube(const wchar_t *url);
/* First line of `yt-dlp --version`, cached per path, size and write time. Returns 1 on success. */
int ytdlp_version(const wchar_t *path, wchar_t *version, size_t count);

typedef struct {
    int ytdlp_found, ffmpeg_found;
    wchar_t ytdlp_path[YT_PATH_LEN], ytdlp_version[YT_VERSION_LEN], ffmpeg_path[YT_PATH_LEN];
} YtTools;
/* with_version 0: lookups and the cached version only, never starts a process (the host's ping).
 * with_version 1: also runs yt-dlp --version when needed (the first run of yt-dlp.exe can take
 * seconds while it unpacks itself; keep it off the interface thread). */
void ytdlp_tools(YtTools *tools, int with_version);
/* "Install yt-dlp: winget install yt-dlp.yt-dlp", plus the ffmpeg command when ffmpeg is missing too. */
void ytdlp_install_hint(int ffmpeg_missing, wchar_t *out, size_t count);

/* ---- arguments ---- */
typedef struct {
    const wchar_t *url;                 /* page address; passed after "--" */
    const wchar_t *download_dir;        /* -P */
    const wchar_t *temp_dir;            /* -P temp:  (<state>\parts\job-<id>) */
    const wchar_t *ffmpeg_path;         /* ffmpeg.exe, or NULL / "" when it is not installed */
    const wchar_t *referrer;            /* optional */
    const wchar_t *user_agent;          /* optional */
    const wchar_t *cookies_file;        /* optional */
    const wchar_t *js_runtime;          /* optional "deno:<path>" / "node:<path>" for --js-runtimes */
    int max_height;                     /* 0: the best picture; else the tallest wanted, e.g. 720 (-S res:720) */
    int audio_mp3;                      /* 1: the sound alone as an MP3 with tags and cover art (needs ffmpeg) */
} YtArgs;
typedef struct {
    const wchar_t *argv[YT_MAX_ARGS];   /* arguments after the program name */
    int count;
    wchar_t temp[YT_PATH_LEN + 8], ffmpeg_dir[YT_PATH_LEN], sort[48];
} YtArgv;
/* The contract's argument list plus `--encoding utf-8` and a post_process print ([delta-step] merge|single).
 * Without ffmpeg: `-f b`, no merge options. max_height limits the picture (yt-dlp then takes the best format no
 * taller, or the smallest when every format is taller); audio_mp3 asks for `-f ba/b -x --audio-format mp3` and
 * needs ffmpeg. Returns 0 when a required value is missing or too long, or for an MP3 without ffmpeg.
 * argv points into args and out. */
int ytdlp_arguments(const YtArgs *args, YtArgv *out);
/* Quotes one argument the way CommandLineToArgvW and the Microsoft C runtime read it back.
 * Returns the length written, or 0 when it does not fit (count includes the terminating NUL). */
size_t ytdlp_quote(const wchar_t *argument, wchar_t *out, size_t count);
/* "<program>" followed by the quoted arguments; heap string (free), NULL when longer than YT_COMMAND_MAX. */
wchar_t *ytdlp_command_line(const wchar_t *program, const wchar_t *const *argv, int count);

/* ---- cookies ---- */
typedef struct {
    const wchar_t *name, *value, *domain, *path;
    int secure, host_only, http_only;
    double expires;                     /* Unix seconds; 0 = session cookie */
} YtCookie;
/* Writes a Netscape cookies.txt (UTF-8) for yt-dlp. Cookies with control characters, an invalid domain
 * or path are skipped and counted in skipped. Returns 1 when the file was written. */
int ytdlp_write_cookies(const wchar_t *path, const YtCookie *cookies, int count, int *skipped);

/* ---- process ---- */
typedef struct {
    const wchar_t *program;             /* full path of an .exe */
    const wchar_t *const *argv;         /* arguments after the program name */
    int argc;
    const wchar_t *directory;           /* working directory, or NULL */
    void (*on_line)(void *context, const char *line, size_t length);   /* UTF-8, without the line end */
    int (*cancelled)(void *context);    /* polled about every 50 ms */
    void *context;
    DWORD timeout_ms;                   /* 0 = no limit */
} YtRunOptions;
enum { YT_RUN_EXITED, YT_RUN_CANCELLED, YT_RUN_TIMEOUT, YT_RUN_FAILED };
/* CreateProcessW without a shell (CREATE_NO_WINDOW) inside a Job object that kills the whole process
 * tree when it closes; stdout and stderr share one pipe that is read line by line on this thread.
 * Cancel and timeout terminate the Job object. YT_RUN_FAILED: could not start (error says why). */
int ytdlp_run(const YtRunOptions *options, DWORD *exit_code, wchar_t *error, size_t error_count);

/* ---- output ---- */
enum { YT_LINE_OTHER, YT_LINE_PROGRESS, YT_LINE_TITLE, YT_LINE_FILE, YT_LINE_MERGING, YT_LINE_ERROR };
typedef struct {
    /* last [delta] line; -1 = NA */
    double downloaded, total, estimate, speed, eta;
    char status[16];
    /* yt-dlp reports the video and the sound downloads separately, each from zero: these add them up */
    uint64_t bytes, size;               /* size 0 = unknown */
    int size_estimated;                 /* size includes total_bytes_estimate */
    int downloads_finished;
    int merging;                        /* a post-processing step is running */
    int joining;                        /* that step merges separate video and sound ([delta-step] merge, [Merger]) */
    wchar_t title[YT_TITLE_LEN];
    wchar_t file[YT_PATH_LEN];
    wchar_t error[YT_ERROR_LEN];        /* last ERROR: line without the prefix */
    /* internal */
    uint64_t finished_bytes;
    double current_bytes, current_size;
    int current_finished, current_estimated;
} YtState;
void ytdlp_state_init(YtState *state);
/* Returns the YT_LINE_* kind; YT_LINE_OTHER lines change nothing. */
int ytdlp_parse_line(YtState *state, const char *line, size_t length);

/* ---- one run of a media job ---- */
typedef struct {
    const wchar_t *url, *download_dir, *temp_dir, *referrer, *user_agent;
    const YtCookie *cookies;
    int cookie_count;
    void (*update)(void *context, const YtState *state, int line_kind);
    int (*cancelled)(void *context);
    void *context;
    int max_height;                     /* as in YtArgs */
    int audio_mp3;                      /* as in YtArgs; without ffmpeg the run ends with YT_NEEDS_TOOL */
} YtJob;
enum { YT_DONE, YT_FAILED, YT_CANCELLED, YT_NEEDS_TOOL };
typedef struct {
    int result;                         /* YT_DONE, YT_FAILED, YT_CANCELLED or YT_NEEDS_TOOL */
    DWORD exit_code;
    wchar_t file[YT_PATH_LEN];          /* YT_DONE: the saved file */
    wchar_t title[YT_TITLE_LEN];
    wchar_t message[YT_MESSAGE_LEN];    /* YT_FAILED / YT_NEEDS_TOOL: text for the person */
} YtOutcome;
/* What a job reports when an MP3 is wanted and ffmpeg is missing. */
#define YT_MP3_NEEDS_FFMPEG L"MP3 needs ffmpeg. Install it with: winget install Gyan.FFmpeg"
/* Finds the tools, writes temp_dir\cookies.txt when there are cookies, runs yt-dlp, parses its output
 * and deletes the cookies file again. Completed = exit code 0 and a reported file that exists; exit code 0
 * without one is "yt-dlp finished but saved no file.", otherwise the last ERROR: line or the exit code. */
int ytdlp_download(const YtJob *job, YtOutcome *outcome);
/* Removing a media job: deletes what yt-dlp left in its temporary folder (files, and files in folders one
 * level down; links are never followed), then the folder. Only folders named job-* are touched.
 * Returns 1 when the folder is gone. */
int ytdlp_clear_temp(const wchar_t *dir);

#endif
