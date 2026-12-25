#include "download_manager.h"
#include "config.h"
#include "http_module.h"
#include "platform_utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <wchar.h>
#include <zlib.h>

#ifdef _WIN32
#include <sys/stat.h>
#include <direct.h>
#include <io.h>
#include <fcntl.h>
#define dm_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#define dm_mkdir(p) mkdir(p, 0755)
#endif

#include <curl/curl.h>
#ifdef BUILD_CONSOLE
#include "console_log.h"
#else
#include "ui.h"
#endif
#include "gui.h"

/* Path constants for persistence */
#define DB_PATH      "dl_items.db"
#define ARCHIVE_PATH "dl_history.gz"
#define ARCHIVE_MAX_RECORDS 500  /* history entries restored at startup */

/* ------------------------------------------------------------------ */
/* Debug logging (writes to ludo.log; thread-safe, always on) */
/* ------------------------------------------------------------------ */

#include <stdarg.h>
#include "dm_log.h"

static FILE *g_log_fp = NULL;
static ludo_mutex_t g_log_mutex;
static int g_log_mutex_init = 0;
static int g_log_enabled = 0; /* runtime toggle: enabled in DEBUG or when LUDO_DEBUG=1 */

/* Forward declarations for platform-aware helpers defined later in this file */
#ifdef _WIN32
static int dm_stat_utf8(const char *path, struct _stat64 *st);
#else
static int dm_stat_utf8(const char *path, struct stat *st);
#endif
static int dm_rename_utf8(const char *old_path, const char *new_path);
static int dm_remove_utf8(const char *path);

void dm_log_init(void) {
    if (!g_log_mutex_init) { ludo_mutex_init(&g_log_mutex); g_log_mutex_init = 1; }

    /* ludo.log is the application log, not only a debug channel: keep it
       enabled in every build so ludo.log*()/gui_log() output survives a
       Release run. Append so a previous session is not truncated. */
    g_log_enabled = 1;

    g_log_fp = fopen_utf8("ludo.log", "a");
    if (!g_log_fp) { g_log_enabled = 0; return; }
    /* Header line so runs are separated */
    fprintf(g_log_fp, "\n===== dm session start =====\n");
    fflush(g_log_fp);
}

void dm_log(const char *fmt, ...) {
    if (!g_log_mutex_init) return;
    ludo_mutex_lock(&g_log_mutex);
    if (!g_log_fp) { ludo_mutex_unlock(&g_log_mutex); return; }

    /* Timestamp */
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    char ts[32];
    strftime(ts, sizeof(ts), "%H:%M:%S", tm_info);
    fprintf(g_log_fp, "[%s] ", ts);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log_fp, fmt, ap);
    va_end(ap);
    fprintf(g_log_fp, "\n");
    fflush(g_log_fp);
    ludo_mutex_unlock(&g_log_mutex);
}

void dm_log_close(void) {
    if (!g_log_mutex_init) return;

    ludo_mutex_lock(&g_log_mutex);
    if (g_log_fp) {
        fprintf(g_log_fp, "===== dm session end =====\n");
        fflush(g_log_fp);
        fclose(g_log_fp);
        g_log_fp = NULL;
    }
    ludo_mutex_unlock(&g_log_mutex);
    ludo_mutex_destroy(&g_log_mutex);
    g_log_mutex_init = 0;
}

/* ------------------------------------------------------------------ */
/* Internal types                                                       */
/* ------------------------------------------------------------------ */

typedef struct HeaderCtx HeaderCtx;

/* WriteCtx extended: includes offset already on disk before this request */
typedef struct {
    FILE  *fp;
    int    download_id;
    Download *download;
    int   *pause_flag;
    int   *cancel_flag;
    int64_t resume_offset;  
    time_t  last_ui_tick;   
    CURL   *curl;                   /* ADDED: For speed optimization */
    size_t  bytes_since_last_flush; /* ADDED: Flush tracker */
    HeaderCtx *header_ctx;
    const char *path;
    int     resume_checked;
    int64_t attempt_bytes;          /* bytes written during this attempt */
} WriteCtx;

/* Context for the response-header callback */
struct HeaderCtx {
    char filename[512];   /* set if Content-Disposition provides one */
    int  has_filename;
    int  download_id;     /* filled by perform_download so header_cb can dispatch */
    int64_t content_length; /* parsed or obtained from HEAD */
    long response_code;   /* parsed from the HTTP status line */
};

/* Forward declare gui_dispatch_update so header_cb may call it before its
   static definition later in this file. */
static void gui_dispatch_update(const ProgressUpdate *update);
static void decode_filename_component(const char *src, char *dst, size_t dst_sz);
static void header_ctx_set_filename(HeaderCtx *hctx, const char *src, size_t len);
/* curl header callback — extracts filename from Content-Disposition */
static size_t header_cb(char *buf, size_t size, size_t nitems, void *userdata)
{
    size_t total = size * nitems;
    HeaderCtx *hctx = (HeaderCtx *)userdata;

    /* Work on a null-terminated copy so we can use str functions safely */
    if (total >= 4096) return total;   /* ignore absurdly long headers */
    char line[4096];
    memcpy(line, buf, total);
    line[total] = '\0';
    /* Strip trailing \r\n */
    for (size_t i = total; i > 0; i--) {
        if (line[i - 1] == '\r' || line[i - 1] == '\n') line[i - 1] = '\0';
        else break;
    }

#ifdef DEBUG
    dm_log("[curl response header] %s", line);
#endif

    if (strncmp(line, "HTTP/", 5) == 0) {
        long code = 0;
        if (sscanf(line, "HTTP/%*s %ld", &code) == 1) {
            hctx->response_code = code;
        }
    }

    /* Content-Disposition: ...; filename="foo.zip" or filename=foo.zip
     * Skip RFC 5987 extended notation (filename*=) — only handle plain filename= */
    {
        char *cd = NULL;
        if ((cd = strstr(line, "Content-Disposition:")) != NULL ||
            (cd = strstr(line, "content-disposition:")) != NULL) {

            /* Search for plain 'filename=' but NOT 'filename*=' */
            char *search = cd;
            char *fn = NULL;
            while ((fn = strstr(search, "filename=")) != NULL) {
                /* Make sure the char before '=' is not '*' (RFC 5987 extended) */
                if (fn > search && *(fn - 1) == '*') {
                    search = fn + 9;
#ifdef DEBUG
                    dm_log("[header_cb] skipping filename*= (RFC 5987 extended)");
#endif
                    continue;
                }
                break;
            }

            if (fn) {
                fn += 9; /* skip "filename=" */
#ifdef DEBUG
                dm_log("[header_cb] filename= value starts with: %.80s", fn);
#endif
                /* Handle quoted value */
                if (*fn == '"') {
                    fn++;
                    char *end = strchr(fn, '"');
                    if (end) {
                        header_ctx_set_filename(hctx, fn, (size_t)(end - fn));
                    }
                } else {
                    /* unquoted value — ends at whitespace or ; */
                    size_t len = strcspn(fn, " ;\r\n");
                    if (len > 0) {
                        header_ctx_set_filename(hctx, fn, len);
                    }
                }
            }
        }
    }

    return total;
}

/* Data packet posted to the GUI thread via uiQueueMain */
typedef struct {
    ProgressUpdate      update;
    progress_callback_t cb;
    void               *user_data;
} GuiUpdatePkt;

/* ------------------------------------------------------------------ */
/* Module-level state                                                   */
/* ------------------------------------------------------------------ */

static struct {
    Download           *list;          /* singly-linked list of downloads */
    int                 next_id;
    ludo_mutex_t        list_mutex;

    TaskQueue           queue;         /* URL tasks from GUI         */
    ludo_thread_t      *workers;
    int                 num_workers;

    progress_callback_t progress_cb;
    void               *progress_cb_data;

    char                output_dir[1024];

    CURLSH             *share;
    ludo_mutex_t        share_mutex;

    int                 initialized;
    int                 running;
    int                 shutting_down;
    int                 shutdown_complete;
} g_mgr;

/* ------------------------------------------------------------------ */
/* Helpers                                                              */
/* ------------------------------------------------------------------ */

/* Called on the GUI/main thread by uiQueueMain */
static void gui_update_on_main(void *data) {
    GuiUpdatePkt *p = (GuiUpdatePkt *)data;
    p->cb(&p->update, p->user_data);
    free(p);
}

static void share_lock_cb(CURL *handle, curl_lock_data data,
                          curl_lock_access access, void *userptr) {
    (void)handle; (void)data; (void)access;
    ludo_mutex_lock((ludo_mutex_t *)userptr);
}

static void share_unlock_cb(CURL *handle, curl_lock_data data, void *userptr) {
    (void)handle; (void)data;
    ludo_mutex_unlock((ludo_mutex_t *)userptr);
}

static void gui_dispatch_update(const ProgressUpdate *update) {
    if (!g_mgr.progress_cb) return;

    GuiUpdatePkt *pkt = (GuiUpdatePkt *)malloc(sizeof(GuiUpdatePkt));
    if (!pkt) return;
    pkt->update    = *update;
    pkt->cb        = g_mgr.progress_cb;
    pkt->user_data = g_mgr.progress_cb_data;

    uiQueueMain(gui_update_on_main, pkt);
}

static int dm_hex_value(int ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    ch = tolower((unsigned char)ch);
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    return -1;
}

static void decode_filename_component(const char *src, char *dst, size_t dst_sz) {
    size_t pos = 0;

    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src) return;

    while (*src != '\0' && pos + 1 < dst_sz) {
        unsigned char ch = (unsigned char)*src++;
        if (ch == '%' && src[0] != '\0' && src[1] != '\0') {
            int hi = dm_hex_value((unsigned char)src[0]);
            int lo = dm_hex_value((unsigned char)src[1]);
            if (hi >= 0 && lo >= 0) {
                ch = (unsigned char)((hi << 4) | lo);
                src += 2;
            }
        }

        if (ch < 32 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' ||
            ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            ch = '_';
        }

        dst[pos++] = (char)ch;
    }

    dst[pos] = '\0';
    if (dst[0] == '\0') {
        strncpy(dst, "download", dst_sz - 1);
        dst[dst_sz - 1] = '\0';
    }
}

static void header_ctx_set_filename(HeaderCtx *hctx, const char *src, size_t len) {
    char raw[512];
    char decoded[512];
    ProgressUpdate upd;

    if (!hctx || !src || len == 0 || hctx->has_filename) return;

    if (len >= sizeof(raw)) len = sizeof(raw) - 1;
    memcpy(raw, src, len);
    raw[len] = '\0';
    decode_filename_component(raw, decoded, sizeof(decoded));

    strncpy(hctx->filename, decoded, sizeof(hctx->filename) - 1);
    hctx->filename[sizeof(hctx->filename) - 1] = '\0';
    hctx->has_filename = 1;

#ifdef DEBUG
    dm_log("[header_cb] parsed filename: raw='%s' decoded='%s'", raw, hctx->filename);
#endif

    memset(&upd, 0, sizeof(upd));
    upd.status.id = hctx->download_id;
    strncpy(upd.status.filename, hctx->filename, sizeof(upd.status.filename) - 1);
    upd.status.filename[sizeof(upd.status.filename) - 1] = '\0';
    upd.status.state = DOWNLOAD_STATE_RUNNING;
    gui_dispatch_update(&upd);
}

/* Derive filename from URL (last path segment) */
static void filename_from_url(const char *url, char *out, size_t out_sz) {
    char encoded[1024];
    const char *last_slash = strrchr(url, '/');
    const char *start = last_slash ? last_slash + 1 : url;
    /* strip query string */
    const char *q = strpbrk(start, "?#");
    size_t len = q ? (size_t)(q - start) : strlen(start);
    if (len == 0) {
        strncpy(out, "download", out_sz - 1);
        out[out_sz - 1] = '\0';
        return;
    }
    if (len >= sizeof(encoded)) len = sizeof(encoded) - 1;
    memcpy(encoded, start, len);
    encoded[len] = '\0';
    decode_filename_component(encoded, out, out_sz);
}

/* Compose the on-disk path of a download into path. Returns 1 when the whole
   path fitted in path_sz, 0 when it had to be truncated. */
static int build_download_path(const Download *d, char *path, size_t path_sz) {
    const char *sep = "";
    size_t dlen = strlen(d->output_dir);
    int n;
    if (dlen > 0) {
        char last = d->output_dir[dlen - 1];
        if (last != '/' && last != '\\') sep = "/";
    }
    n = snprintf(path, path_sz, "%s%s%s", d->output_dir, sep, d->status.filename);
    return (n >= 0 && (size_t)n < path_sz);
}

static void probe_download_head(const char *url, HeaderCtx *hctx, const CookieSource *cookies) {
    const LudoConfig *cfg = ludo_config_get();
    CURL *head;
    curl_off_t cl = 0;

    if (!url || !hctx) return;

    head = curl_easy_init();
    if (!head) return;
    if (g_mgr.share) curl_easy_setopt(head, CURLOPT_SHARE, g_mgr.share);

    curl_easy_setopt(head, CURLOPT_URL, url);
    curl_easy_setopt(head, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(head, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(head, CURLOPT_HEADERDATA, hctx);
    curl_easy_setopt(head, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(head, CURLOPT_MAXREDIRS, (long)(cfg ? cfg->max_redirect : 10));
    /* Bound a synchronous preflight so a stalling server cannot block the
       URL worker thread indefinitely. */
    curl_easy_setopt(head, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(head, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(head, CURLOPT_USERAGENT,
                     "Mozilla/5.0 (Windows NT 10.0; Win64; x64)");
    curl_apply_cookie_source(head, cookies);
#ifdef DEBUG
    curl_setup_debug(head, "dm_probe");
#endif
    CURLcode head_res = curl_easy_perform(head);
    if (head_res == CURLE_OK) {
        if (curl_easy_getinfo(head, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl) == CURLE_OK && cl > 0) {
            hctx->content_length = (int64_t)cl;
        }
    } else {
        dm_log("[probe] HEAD %s failed: %s", url, curl_easy_strerror(head_res));
    }
    curl_easy_cleanup(head);
}

static int download_should_retry(CURLcode res, long http_code) {    if (res == CURLE_OPERATION_TIMEDOUT ||
        res == CURLE_COULDNT_CONNECT ||
        res == CURLE_COULDNT_RESOLVE_HOST ||
        res == CURLE_GOT_NOTHING ||
        res == CURLE_RECV_ERROR ||
        res == CURLE_SEND_ERROR ||
        res == CURLE_PARTIAL_FILE) {
        return 1;
    }

    if (res == CURLE_OK) {
        if (http_code == 408 || http_code == 409 || http_code == 425 ||
            http_code == 429 || (http_code >= 500 && http_code <= 599)) {
            return 1;
        }
    }

    return 0;
}

#ifdef _WIN32

static int dm_stat_utf8(const char *path, struct _stat64 *st) {
    int rv;
    wchar_t *wpath = utf8_to_wide_dup(path);

    if (!wpath) return -1;
    rv = _wstat64(wpath, st);
    free(wpath);
    return rv;
}

/* Replace a destination the caller owns.  Used by the persistence layer, where
   overwriting the existing database/archive is the intended behaviour. */
static int dm_rename_utf8(const char *old_path, const char *new_path) {
    int rv;
    wchar_t *wold = utf8_to_wide_dup(old_path);
    wchar_t *wnew = utf8_to_wide_dup(new_path);

    if (!wold || !wnew) {
        free(wold);
        free(wnew);
        return -1;
    }
    rv = MoveFileExW(wold, wnew, MOVEFILE_REPLACE_EXISTING);
    free(wold);
    free(wnew);
    /* Normalise to the POSIX convention (0 = success) so callers can test a
       single meaning on every platform. */
    return rv ? 0 : -1;
}

static int dm_remove_utf8(const char *path) {
    int rv;
    wchar_t *wpath = utf8_to_wide_dup(path);

    if (!wpath) return -1;
    rv = _wremove(wpath);
    free(wpath);
    return rv;
}
#else
static int dm_stat_utf8(const char *path, struct stat *st) {
    return stat(path, st);
}

static int dm_rename_utf8(const char *old_path, const char *new_path) {
    return rename(old_path, new_path);
}

static int dm_remove_utf8(const char *path) {
    return remove(path);
}
#endif

static void sync_download_size_from_disk(Download *d) {
    if (!d || d->status.filename[0] == '\0') return;

    char path[2048];
#ifdef _WIN32
    struct _stat64 st;
#else
    struct stat st;
#endif

    (void)build_download_path(d, path, sizeof(path));
    if (dm_stat_utf8(path, &st) != 0) return;

    d->status.downloaded_bytes = (int64_t)st.st_size;
    if (d->status.total_bytes > 0) {
        d->status.progress = (100.0 * (double)st.st_size) / (double)d->status.total_bytes;
        if (d->status.progress < 0.0) d->status.progress = 0.0;
        if (d->status.progress > 100.0) d->status.progress = 100.0;
    }
}

/* curl progress callback (CURLOPT_XFERINFOFUNCTION) */
static int xfer_info_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                        curl_off_t ultotal, curl_off_t ulnow)
{
    (void)ultotal; (void)ulnow;
    WriteCtx *ctx = (WriteCtx *)clientp;

    /* Check cancellation */
    if (*ctx->cancel_flag) return 1; /* aborts transfer */
    if (ctx->download && atomic_load_explicit(&ctx->download->stop_requested, memory_order_relaxed)) return 1;

    /* Throttle GUI updates to once per second to avoid flooding uiQueueMain */
    time_t now = time(NULL);
    if (now == ctx->last_ui_tick) return 0;
    time_t prev_tick = ctx->last_ui_tick;
    ctx->last_ui_tick = now;

    /* Sample the transfer speed once per update; curl_easy_getinfo has its
       own internal locking, so this does not need list_mutex. */
    curl_off_t curl_speed = 0;
    double speed_bps;
    if (curl_easy_getinfo(ctx->curl, CURLINFO_SPEED_DOWNLOAD_T, &curl_speed) != CURLE_OK)
        curl_speed = 0;
    speed_bps = (double)curl_speed;

    ludo_mutex_lock(&g_mgr.list_mutex);
    Download *d = NULL;
    for (Download *it = g_mgr.list; it; it = it->next) {
        if (it->status.id == ctx->download_id) { d = it; break; }
    }
    if (d) {
        /* Honor requested pause set via download_manager_pause() */
        if (d->status.state == DOWNLOAD_STATE_PAUSED) {
            ludo_mutex_unlock(&g_mgr.list_mutex);
            return 1; /* Returning non-zero aborts the libcurl transfer gracefully */
        }
        /* dlnow/dltotal are relative to this request (post-resume);
           add the already-downloaded offset to get absolute counts. */
        int64_t abs_now   = (int64_t)dlnow   + ctx->resume_offset;
        int64_t abs_total = (dltotal > 0)
                              ? (int64_t)dltotal + ctx->resume_offset
                              : d->status.total_bytes;
        d->status.downloaded_bytes = abs_now;
        if (abs_total > 0) d->status.total_bytes = abs_total;
        d->status.progress = (d->status.total_bytes > 0)
                        ? (100.0 * (double)abs_now / (double)d->status.total_bytes)
                        : 0.0;
        /* Only mark RUNNING if not paused (checked above) */
        d->status.state = DOWNLOAD_STATE_RUNNING;
        d->status.speed_bps = speed_bps;
    }
    ProgressUpdate upd = {0};
    if (d) {
        upd.status = d->status;  // copy under lock
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);

    if (d) {
        gui_dispatch_update(&upd);
    }

    return 0;
}

/* curl write callback — streams bytes straight to disk */
static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    WriteCtx *ctx = (WriteCtx *)userdata;
    if (*ctx->cancel_flag) {
        dm_log("[write_cb] id=%d cancelled, aborting", ctx->download_id);
        return 0;
    }
    if (ctx->download && atomic_load_explicit(&ctx->download->stop_requested, memory_order_relaxed)) {
        dm_log("[write_cb] id=%d stop requested, aborting", ctx->download_id);
        return 0;
    }
    if (!ctx->fp) {
        dm_log("[write_cb] id=%d fp is NULL!", ctx->download_id);
        return 0;
    }

    /* An HTTP error body is not part of the file and must not become the
       starting offset of a subsequent retry. */
    if (ctx->header_ctx && ctx->header_ctx->response_code >= 400)
        return size * nmemb;

    if (ctx->resume_offset > 0 && !ctx->resume_checked) {
        long response_code = ctx->header_ctx ? ctx->header_ctx->response_code : 0;
        if (response_code == 200) {
            dm_log("[write_cb] id=%d server ignored resume request; restarting from byte 0", ctx->download_id);
            fclose(ctx->fp);
            ctx->fp = fopen_utf8(ctx->path, "wb");
            if (!ctx->fp) {
                dm_log("[write_cb] id=%d reopen failed for fresh download: %s (errno=%d)",
                       ctx->download_id, ctx->path, errno);
                return 0;
            }
            ctx->resume_offset = 0;
        } else if (response_code != 206) {
            dm_log("[write_cb] id=%d unexpected resume response code %ld; aborting to avoid corruption",
                   ctx->download_id, response_code);
            return 0;
        }
        ctx->resume_checked = 1;
    }
    
    size_t written = fwrite(ptr, size, nmemb, ctx->fp);
    size_t bytes_written = written * size;
    
    /* BEST PRACTICE: Periodic Flushing */
    ctx->bytes_since_last_flush += bytes_written;
    if (ctx->bytes_since_last_flush >= 64 * 1024) {
        fflush(ctx->fp);
        ctx->bytes_since_last_flush = 0;
    }
    
    /* Bytes this callback has added to the file in this attempt.  The total on
       disk is used as the resume provenance, so a file we did not write is
       never mistaken for a partial download. */
    ctx->attempt_bytes += (int64_t)bytes_written;
    if (ctx->download) {
        int64_t on_disk = ctx->resume_offset + ctx->attempt_bytes;
        if (ctx->resume_offset == 0 || ctx->resume_checked)
            ctx->download->resume_bytes = on_disk;
    }

    if (written != nmemb) {
        dm_log("[write_cb] id=%d fwrite partial: expected %zu, wrote %zu",
               ctx->download_id, nmemb, written);
    }
    return written;
}

static void ensure_directory(const char *full_path) {
    char buf[2048];
    char *p;
    size_t len;

    if (!full_path || full_path[0] == '\0') return;

    strncpy(buf, full_path, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    len = strlen(buf);

    /* Strip filename: walk back to last path separator */
    while (len > 0 && buf[len - 1] != '/' && buf[len - 1] != '\\') {
        buf[--len] = '\0';
    }
    if (len == 0) return; /* no directory component */

    /* Remove trailing separator(s) */
    while (len > 0 && (buf[len - 1] == '/' || buf[len - 1] == '\\')) {
        buf[--len] = '\0';
    }
    if (len == 0) return;

    /* Recursively create each component */
    for (p = buf; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
            if (p > buf && buf[0] != '\0')
                dm_mkdir(buf);
            *p = saved;
        }
    }
    dm_mkdir(buf);
}

/* Create a file that must not already exist.  Returns NULL with errno set to
   EEXIST when the name is taken.  Using exclusive creation makes "is this name
   free?" and "claim it" a single step, so two workers cannot both decide the
   same name is available. */
static FILE *open_exclusive_utf8(const char *path) {
#ifdef _WIN32
    int fd;
    wchar_t *wpath = utf8_to_wide_dup(path);
    if (!wpath) return NULL;
    fd = _wopen(wpath, _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY,
                _S_IREAD | _S_IWRITE);
    free(wpath);
    if (fd < 0) return NULL;
    return _fdopen(fd, "wb");
#else
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (fd < 0) return NULL;
    return fdopen(fd, "wb");
#endif
}

/* Build "dir/name.ext", "dir/name (1).ext", ... and claim the first name that
   does not exist yet, atomically.  On success the caller owns the returned
   stream, `filename` holds the claimed basename, and `out_path` its full path.
   The caller must have already excluded "use the existing file" (resume). */
static FILE *open_with_available_name(const char *dir, const char *sep,
                                      char *filename, size_t filename_sz,
                                      char *out_path, size_t out_sz) {
    char base[384];
    char ext[64] = "";
    char candidate[448];
    char full_name[512];
    char *dot;

    strncpy(base, filename, sizeof(base) - 1);
    base[sizeof(base) - 1] = '\0';

    dot = strrchr(base, '.');
    if (dot && dot != base) {
        strncpy(ext, dot, sizeof(ext) - 1);
        ext[sizeof(ext) - 1] = '\0';
        *dot = '\0';
    }

    for (int i = 0; i < 1000; i++) {
        char try_path[2048];
        FILE *fp;

        if (i == 0)
            snprintf(candidate, sizeof(candidate), "%s", base);
        else
            snprintf(candidate, sizeof(candidate), "%s (%d)", base, i);

        snprintf(full_name, sizeof(full_name), "%s%s", candidate, ext);
        snprintf(try_path, sizeof(try_path), "%s%s%s", dir, sep, full_name);

        fp = open_exclusive_utf8(try_path);
        if (fp) {
            snprintf(filename, filename_sz, "%s", full_name);
            snprintf(out_path, out_sz, "%s", try_path);
            return fp;
        }
        if (errno != EEXIST) {
            /* Not a name collision (permissions, missing directory, ...):
               report it through the usual open-failure path instead of
               silently walking the suffix list. */
            if (i == 0) {
                snprintf(filename, filename_sz, "%s", full_name);
                snprintf(out_path, out_sz, "%s", try_path);
            }
            return NULL;
        }
    }

    errno = EEXIST;
    return NULL;
}

static void perform_download(Download *d) {
    const LudoConfig *cfg = ludo_config_get();
    const char *sep = "";
    size_t dlen;
    HeaderCtx hctx;
    char path[2048];
    CURLcode res = CURLE_OK;
    long http_code = 0;
    int transfer_success = 0;
    int should_skip;
    char final_filename_from_header[512] = {0};
    int max_attempts = cfg ? (cfg->max_download_retry + 1) : 1;

    dm_log("[perform_download] id=%d url=%s", d->status.id, d->url);
    dm_log("[perform_download] output_dir=%s  filename=%s", d->output_dir, d->status.filename);

    ludo_mutex_lock(&g_mgr.list_mutex);
    should_skip = g_mgr.shutting_down || d->stop_requested || d->status.state == DOWNLOAD_STATE_PAUSED;
    ludo_mutex_unlock(&g_mgr.list_mutex);
    if (should_skip) return;

    dlen = strlen(d->output_dir);
    if (dlen > 0) {
        char last = d->output_dir[dlen - 1];
        if (last != '/' && last != '\\') sep = "/";
    }

    memset(&hctx, 0, sizeof(hctx));
    hctx.download_id = d->status.id;
    if (d->has_preflight) {
        hctx.response_code = d->preflight_status_code;
        hctx.content_length = d->preflight_content_length;
        if (d->preflight_filename[0] != '\0') {
            strncpy(hctx.filename, d->preflight_filename, sizeof(hctx.filename) - 1);
            hctx.filename[sizeof(hctx.filename) - 1] = '\0';
            hctx.has_filename = 1;
        }
    } else {
        probe_download_head(d->url, &hctx, &d->cookies);
    }

    if (hctx.has_filename) {
        ludo_mutex_lock(&g_mgr.list_mutex);
        strncpy(d->status.filename, hctx.filename, sizeof(d->status.filename) - 1);
        d->status.filename[sizeof(d->status.filename) - 1] = '\0';
        ludo_mutex_unlock(&g_mgr.list_mutex);
    }

    snprintf(path, sizeof(path), "%s%s%s", d->output_dir, sep, d->status.filename);
    http_code = hctx.response_code;

    /* [OPTIMIZATION 1]: Initialize the CURL handle OUTSIDE the retry loop 
     * to enable DNS caching and TLS/TCP connection reuse. */
    CURL *curl = curl_easy_init();
    if (!curl) {
        ProgressUpdate upd = {0};
        upd.status.id = d->status.id;
        upd.status.state = DOWNLOAD_STATE_FAILED;
        strncpy(upd.status.filename, d->status.filename, sizeof(upd.status.filename) - 1);
        snprintf(upd.error_msg, sizeof(upd.error_msg), "Failed to initialize curl handle");
        ludo_mutex_lock(&g_mgr.list_mutex);
        d->status.state = DOWNLOAD_STATE_FAILED;
        ludo_mutex_unlock(&g_mgr.list_mutex);
        gui_dispatch_update(&upd);
        return;
    }
    if (g_mgr.share) curl_easy_setopt(curl, CURLOPT_SHARE, g_mgr.share);

    int claimed_path = 0;
    for (int attempt = 0; attempt < max_attempts; attempt++) {
        curl_off_t resume_from = 0;
        int reuse_empty = 0;
        FILE *fp = NULL;
        int pause_flag = 0;
        int cancel_flag = 0;
        HeaderCtx hctx_local;
        WriteCtx ctx;

        memset(&hctx_local, 0, sizeof(hctx_local));
        memcpy(&hctx_local, &hctx, sizeof(hctx_local));
        hctx_local.download_id = d->status.id;

        {
#ifdef _WIN32
            struct _stat64 st;
#else
            struct stat st;
#endif
            int have_existing = (dm_stat_utf8(path, &st) == 0);
            int ours = (have_existing && (int64_t)st.st_size == d->resume_bytes &&
                        d->resume_bytes > 0);
            /* Zero bytes alone do not prove ownership. Only reuse an empty
               path we claimed during this run of the download. */
            reuse_empty = claimed_path && have_existing && st.st_size == 0
                          && d->resume_bytes == 0;

            if (ours && hctx.content_length > 0 &&
                (int64_t)st.st_size == hctx.content_length) {
                ProgressUpdate upd = {0};
                ludo_mutex_lock(&g_mgr.list_mutex);
                d->status.downloaded_bytes = (int64_t)st.st_size;
                d->status.total_bytes = (int64_t)st.st_size;
                d->status.state = DOWNLOAD_STATE_COMPLETED;
                d->status.progress = 100.0;
                ludo_mutex_unlock(&g_mgr.list_mutex);
                upd.status.id = d->status.id;
                upd.status.state = DOWNLOAD_STATE_COMPLETED;
                upd.status.progress = 100.0;
                upd.status.downloaded_bytes = d->status.downloaded_bytes;
                upd.status.total_bytes = d->status.total_bytes;
                strncpy(upd.status.filename, d->status.filename, sizeof(upd.status.filename) - 1);
                gui_dispatch_update(&upd);

                curl_easy_cleanup(curl); /* Cleanup on early exit */
                return;
            }
            if (ours) {
                /* A partial file this download wrote earlier: continue it. */
                resume_from = (curl_off_t)st.st_size;
            }
            /* When a non-matching file occupies the name, the exclusive-open
               below claims a free "name (n)" instead, leaving it untouched. */
        }

        ensure_directory(path);
        if (resume_from > 0) {
            /* Provenance already established above: only our own partial file
               is ever opened for append. */
            fp = fopen_utf8(path, "ab");
        } else if (reuse_empty) {
            fp = fopen_utf8(path, "r+b");
        } else {
            /* Claim the name atomically so two workers starting together cannot
               both decide the same free name is available. */
            ludo_mutex_lock(&g_mgr.list_mutex);
            fp = open_with_available_name(d->output_dir, sep,
                                          d->status.filename,
                                          sizeof(d->status.filename),
                                          path, sizeof(path));
            ludo_mutex_unlock(&g_mgr.list_mutex);
            if (fp) {
                claimed_path = 1;
                d->resume_bytes = 0;
                dm_log("[perform_download] id=%d writing to %s",
                       d->status.id, path);
            }
        }
        if (!fp) {
            ProgressUpdate upd = {0};
            upd.status.id = d->status.id;
            upd.status.state = DOWNLOAD_STATE_FAILED;
            snprintf(upd.error_msg, sizeof(upd.error_msg), "Cannot open output file: %.220s", path);
            ludo_mutex_lock(&g_mgr.list_mutex);
            d->status.state = DOWNLOAD_STATE_FAILED;
            ludo_mutex_unlock(&g_mgr.list_mutex);
            gui_dispatch_update(&upd);
            
            curl_easy_cleanup(curl); /* Cleanup on early exit */
            return;
        }

        ctx.fp = fp;
        ctx.download_id = d->status.id;
        ctx.download = d;
        ctx.pause_flag = &pause_flag;
        ctx.cancel_flag = &cancel_flag;
        ctx.resume_offset = (int64_t)resume_from;
        ctx.last_ui_tick = 0;
        ctx.curl = curl;
        ctx.bytes_since_last_flush = 0;
        ctx.header_ctx = &hctx_local;
        ctx.path = path;
        ctx.resume_checked = 0;
        ctx.attempt_bytes = 0;

        ludo_mutex_lock(&g_mgr.list_mutex);
        d->curl_handle = (void *)curl;
        d->fp = fp;
        d->stop_requested = 0;
        d->status.start_time = time(NULL);
        ludo_mutex_unlock(&g_mgr.list_mutex);

        /* [OPTIMIZATION 2]: Reset options to ensure a clean slate for the retry 
         * without terminating the underlying pooled connections. */
        curl_easy_reset(curl);

        curl_easy_setopt(curl, CURLOPT_URL, d->url);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_info_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, (long)(cfg ? cfg->max_redirect : 10));
        curl_setup_accept_encoding(curl);
        curl_easy_setopt(curl, CURLOPT_USERAGENT,
                         "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/146.0.0.0 Safari/537.36 Edg/146.0.0.0");
        curl_apply_cookie_source(curl, &d->cookies);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hctx_local);
#ifdef DEBUG
        curl_setup_debug(curl, "dm_dl");
#endif
        
        if (resume_from > 0) {
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, resume_from);
        } else if (strstr(d->url, "videoplayback")) {
            /* Some servers (e.g. YouTube) require a Range header even for fresh downloads of certain URLs */
            curl_easy_setopt(curl, CURLOPT_RANGE, "0-");
        }

        if (d->post_data[0] != '\0') {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, d->post_data);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(d->post_data));
        }

        /* Apply any plugin-supplied extra headers */
        struct curl_slist *extra_hdrs = NULL;
        if (d->extra_headers[0] != '\0') {
            char hbuf[sizeof(d->extra_headers)];
            strncpy(hbuf, d->extra_headers, sizeof(hbuf) - 1);
            hbuf[sizeof(hbuf) - 1] = '\0';
            char *line = strtok(hbuf, "\n");
            while (line) {
                size_t len = strlen(line);
                if (len > 0 && line[len - 1] == '\r') line[--len] = '\0';
                if (len > 0)
                    extra_hdrs = curl_slist_append(extra_hdrs, line);
                line = strtok(NULL, "\n");
            }
            if (extra_hdrs)
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, extra_hdrs);
        }

        res = CURLE_OK;
        if (d->browser_cookies) {
            res = curl_easy_setopt(curl, CURLOPT_COOKIELIST, "ALL");
            for (const struct curl_slist *cookie = d->browser_cookies;
                 cookie && res == CURLE_OK; cookie = cookie->next)
                res = curl_easy_setopt(curl, CURLOPT_COOKIELIST, cookie->data);
        }
        if (res == CURLE_OK) res = curl_easy_perform(curl);
        if (extra_hdrs) { curl_slist_free_all(extra_hdrs); extra_hdrs = NULL; }
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

        /* The write callback may have reopened the file to restart a transfer. */
        if (ctx.fp && fclose(ctx.fp) != 0 && res == CURLE_OK && http_code < 400)
            res = CURLE_WRITE_ERROR;
        
        ludo_mutex_lock(&g_mgr.list_mutex);
        d->curl_handle = NULL;
        d->fp = NULL;
        ludo_mutex_unlock(&g_mgr.list_mutex);

        if (res == CURLE_OK && http_code < 400) {
            transfer_success = 1;
            /* Remember the name the GET response asked for.  The file is
               still sitting at `path`; the rename happens below, once the
               transfer has finished and the file handle is closed. */
            if (hctx_local.has_filename) {
                strncpy(final_filename_from_header, hctx_local.filename,
                        sizeof(final_filename_from_header) - 1);
                final_filename_from_header[sizeof(final_filename_from_header) - 1] = '\0';
            }
            break;
        }

        ludo_mutex_lock(&g_mgr.list_mutex);
        should_skip = g_mgr.shutting_down || d->stop_requested || d->status.state == DOWNLOAD_STATE_PAUSED;
        ludo_mutex_unlock(&g_mgr.list_mutex);
        
        if (should_skip) break;
        if (!download_should_retry(res, http_code) || attempt + 1 >= max_attempts) break;
    }

    /* [OPTIMIZATION 3]: Cleanup the handle once the entire transfer process is resolved */
    curl_easy_cleanup(curl);

    if (transfer_success) {
        char final_path[2048];
#ifdef _WIN32
        struct _stat64 st;
#else
        struct stat st;
#endif
        /* The GET response may have supplied a different name than the one the
           file was opened with.  Only adopt it once the file on disk actually
           carries that name, so the recorded filename never points at a path
           that does not exist.  Renaming a finished download is refused if a
           file already occupies the destination. */
        if (final_filename_from_header[0] != '\0' &&
            strcmp(final_filename_from_header, d->status.filename) != 0) {
            char new_path[2048];
            int target_exists;

            snprintf(new_path, sizeof(new_path), "%s%s%s",
                     d->output_dir, sep, final_filename_from_header);
            target_exists = (dm_stat_utf8(new_path, &st) == 0);
            if (!target_exists && dm_rename_utf8(path, new_path) == 0) {
                ludo_mutex_lock(&g_mgr.list_mutex);
                strncpy(d->status.filename, final_filename_from_header,
                        sizeof(d->status.filename) - 1);
                d->status.filename[sizeof(d->status.filename) - 1] = '\0';
                ludo_mutex_unlock(&g_mgr.list_mutex);
                dm_log("[perform_download] id=%d saved as %s (Content-Disposition)",
                       d->status.id, final_filename_from_header);
            } else {
                dm_log("[perform_download] id=%d keeping filename %s "
                       "(cannot rename to %s)",
                       d->status.id, d->status.filename, final_filename_from_header);
            }
        }

        snprintf(final_path, sizeof(final_path), "%s%s%s", d->output_dir, sep, d->status.filename);
        if (dm_stat_utf8(final_path, &st) == 0) {
            ludo_mutex_lock(&g_mgr.list_mutex);
            d->status.downloaded_bytes = (int64_t)st.st_size;
            d->status.total_bytes = (int64_t)st.st_size;
            ludo_mutex_unlock(&g_mgr.list_mutex);
        } else {
            transfer_success = 0;
            res = CURLE_WRITE_ERROR;
        }
    }

    ludo_mutex_lock(&g_mgr.list_mutex);
    d->status.end_time = time(NULL);
    if (transfer_success) {
        d->status.state = DOWNLOAD_STATE_COMPLETED;
        d->status.progress = 100.0;
    } else if (d->status.state != DOWNLOAD_STATE_QUEUED && d->status.state != DOWNLOAD_STATE_PAUSED) {
        d->status.state = DOWNLOAD_STATE_FAILED;
    }
    if (d->status.state != DOWNLOAD_STATE_PAUSED) d->stop_requested = 0;

    {
        int is_deleted = d->marked_for_removal;
        int final_id = d->status.id;
        DownloadState final_state = d->status.state;        time_t start_ts = d->status.start_time;
        time_t finish_ts = d->status.end_time;
        double final_progress = d->status.progress;
        int64_t final_downloaded_bytes = d->status.downloaded_bytes;
        int64_t final_total_bytes = d->status.total_bytes;
        double final_speed_bps = d->status.speed_bps;
        char final_filename[sizeof(d->status.filename)];
        ProgressUpdate upd = {0};

        /* Unlinking and freeing are both left to collect_removed_download(),
           which runs after this worker releases its reference.  Doing either
           here would race the worker's own access to the node. */

        strncpy(final_filename, d->status.filename, sizeof(final_filename) - 1);
        final_filename[sizeof(final_filename) - 1] = '\0';
        ludo_mutex_unlock(&g_mgr.list_mutex);

        if (is_deleted) {
            /* Do NOT unlink or free here.  The worker that called us still owns
               a reference on this node and must be able to release it after we
               return; reclaiming it here is what makes worker_thread's
               worker_refs decrement a use-after-free.  collect_removed_download()
               does the unlink/free once the last reference drops. */
            upd.status.id               = final_id;
            upd.status.state            = DOWNLOAD_STATE_FAILED; /* cancelled = failed */
            upd.status.progress         = final_progress;
            upd.status.start_time       = start_ts;
            upd.status.end_time         = finish_ts;
            upd.status.downloaded_bytes = final_downloaded_bytes;
            upd.status.total_bytes      = final_total_bytes;
            upd.status.speed_bps        = 0.0;
            strncpy(upd.status.filename, final_filename, sizeof(upd.status.filename) - 1);
            upd.marked_for_removal      = 1;
            gui_dispatch_update(&upd);
            return;
        }

        upd.status.id = final_id;
        upd.status.state = final_state;
        upd.status.progress = (final_state == DOWNLOAD_STATE_COMPLETED) ? 100.0 : final_progress;
        upd.status.start_time = start_ts;
        upd.status.end_time = finish_ts;
        upd.status.downloaded_bytes = final_downloaded_bytes;
        upd.status.total_bytes = final_total_bytes;
        upd.status.speed_bps = final_speed_bps;
        strncpy(upd.status.filename, final_filename, sizeof(upd.status.filename) - 1);
        
        if (!transfer_success) {
            if (res != CURLE_OK) {
                strncpy(upd.error_msg, curl_easy_strerror(res), sizeof(upd.error_msg) - 1);
            } else if (http_code >= 400) {
                snprintf(upd.error_msg, sizeof(upd.error_msg), "HTTP %ld", http_code);
            }
        }
        gui_dispatch_update(&upd);
    }
}

/* ------------------------------------------------------------------ */
/* Persistence — dl_items.db + dl_history.gz                           */
/* ------------------------------------------------------------------ */

/*
 * File format: one record per line, fields separated by TAB.
 * Fields: id  url  output_dir  filename  state  progress  speed_bps
 *         total_bytes  downloaded_bytes  start_time  end_time
 */
/* Helper: copy a field while replacing tabs/CR/LF with spaces so the
   on-disk TAB-separated format remains stable. Buffers are sized to
   match the in-memory field sizes. */
static void sanitize_field(const char *src, char *dst, size_t dst_sz) {
    size_t pos = 0;
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src != '\0' && pos + 1 < dst_sz) {
        char c = *src++;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        dst[pos++] = c;
    }
    dst[pos] = '\0';
}

/* Format one record as a TAB-separated line (no trailing newline).
   Field order (v2):
     id url output_dir filename state progress speed_bps total_bytes
     downloaded_bytes start_time end_time page_url extra_headers post_data
     cookie_file cookie_format
   `url` is the URL actually fetched (the plugin-resolved media URL); `page_url`
   is what the user entered, kept so the resolver can re-run after a restart.
   Parsers accept the older 11/12-field layout produced by previous builds. */
static const int DB_FIELD_COUNT = 16;

static void db_format_record(char *buf, size_t bufsz, const Download *d) {
    char s_url[4096];
    char s_output_dir[1024];
    char s_filename[512];
    char s_page_url[4096];
    char s_headers[4096];
    char s_post[4096];
    char s_cookie[sizeof(d->cookies.path)];

    sanitize_field(d->url[0] ? d->url : d->original_url, s_url, sizeof(s_url));
    sanitize_field(d->output_dir, s_output_dir, sizeof(s_output_dir));
    sanitize_field(d->status.filename, s_filename, sizeof(s_filename));
    sanitize_field(d->original_url, s_page_url, sizeof(s_page_url));
    sanitize_field(d->extra_headers, s_headers, sizeof(s_headers));
    sanitize_field(d->post_data, s_post, sizeof(s_post));
    sanitize_field(d->cookies.path, s_cookie, sizeof(s_cookie));

    snprintf(buf, bufsz,
             "%d\t%s\t%s\t%s\t%d\t%.2f\t%.2f\t%lld\t%lld\t%lld\t%lld\t%s\t%s\t%s\t%s\t%d",
             d->status.id, s_url, s_output_dir, s_filename,
             (int)d->status.state, d->status.progress, d->status.speed_bps,
             (long long)d->status.total_bytes, (long long)d->status.downloaded_bytes,
             (long long)d->status.start_time, (long long)d->status.end_time,
             s_page_url, s_headers, s_post, s_cookie, (int)d->cookies.format);
}

static void db_save_and_archive(void) {
    /* Active items go to dl_items.db; completed items go to the rewritten
       dl_history.gz archive.  Rewriting (instead of appending) keeps a record
       from being stored twice, and db_load_archive() reads it back at startup
       so finished downloads are not lost between sessions.  If the archive
       cannot be opened, completed items fall back to the DB. */
    /* Write to a temporary file first for atomic safety against crashes.
       Use text mode so newline semantics are consistent with db_load on
       Windows (CRLF normalization when writing/reading in text mode). */
    FILE *f_db = fopen_utf8(DB_PATH ".tmp", "w");
    gzFile f_gz;
    char record[20480];

    if (!f_db) return;
    f_gz = gzopen(ARCHIVE_PATH ".tmp", "wb");

    ludo_mutex_lock(&g_mgr.list_mutex);
    {
        /* The archive is written oldest-first because db_load_archive() keeps
           the newest records by skipping leading lines, and it caps how many
           entries are restored.  List position cannot express that order (the
           list is newest-first but loaded rows are appended), so completed
           items are sorted by their end time instead. */
        int finished_count = 0;
        for (Download *d = g_mgr.list; d; d = d->next)
            if (d->status.state == DOWNLOAD_STATE_COMPLETED) finished_count++;

        if (finished_count > 0 && f_gz) {
            Download **finished = (Download **)calloc((size_t)finished_count,
                                                      sizeof(*finished));
            if (finished) {
                int n = 0;
                for (Download *d = g_mgr.list; d && n < finished_count; d = d->next)
                    if (d->status.state == DOWNLOAD_STATE_COMPLETED)
                        finished[n++] = d;
                /* Insertion sort: oldest completion first.  Stable for equal
                   timestamps, and history lengths here are small. */
                for (int i = 1; i < n; i++) {
                    Download *key = finished[i];
                    int j = i - 1;
                    while (j >= 0 && finished[j]->status.end_time > key->status.end_time) {
                        finished[j + 1] = finished[j];
                        j--;
                    }
                    finished[j + 1] = key;
                }
                /* Only the newest ARCHIVE_MAX_RECORDS can ever be restored, so
                   older entries are not rewritten. */
                int first = (n > ARCHIVE_MAX_RECORDS) ? (n - ARCHIVE_MAX_RECORDS) : 0;
                for (int i = first; i < n; i++) {
                    db_format_record(record, sizeof(record), finished[i]);
                    gzprintf(f_gz, "%s\n", record);
                }
                free(finished);
            } else {
                dm_log("[save] archive ordering allocation failed, using list order");
                for (Download *d = g_mgr.list; d; d = d->next) {
                    if (d->status.state != DOWNLOAD_STATE_COMPLETED) continue;
                    db_format_record(record, sizeof(record), d);
                    gzprintf(f_gz, "%s\n", record);
                }
            }
        }

        for (Download *d = g_mgr.list; d; d = d->next) {
            /* Determine if the task is finished */
            int is_finished = (d->status.state == DOWNLOAD_STATE_COMPLETED);

            /* TASK 1: Update size from disk for active/paused items before saving */
            if (!is_finished) sync_download_size_from_disk(d);

            /* Completed items were already written to the archive above. */
            if (is_finished && f_gz) continue;

            db_format_record(record, sizeof(record), d);
            fprintf(f_db, "%s\n", record);
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);

    fclose(f_db);
    if (f_gz) {
        /* Atomic replace so a crash mid-save cannot destroy the history. */
        if (gzclose(f_gz) == Z_OK)
            dm_rename_utf8(ARCHIVE_PATH ".tmp", ARCHIVE_PATH);
        else
            dm_remove_utf8(ARCHIVE_PATH ".tmp");
    }

    /* Atomic replace: ensures data isn't corrupted if power is lost during save */
#ifdef _WIN32
    wchar_t *tmp_w = utf8_to_wide_dup(DB_PATH ".tmp");
    wchar_t *db_w  = utf8_to_wide_dup(DB_PATH);
    if (tmp_w && db_w) MoveFileExW(tmp_w, db_w, MOVEFILE_REPLACE_EXISTING);
    free(tmp_w); free(db_w);
#else
    rename(DB_PATH ".tmp", DB_PATH);
#endif
}

/* Parse records from an already-open stream.  The first `skip_lines`
   records (oldest first) are ignored so the archive loader can bound how
   much history is restored. */
static void db_load_file(FILE *f, long skip_lines) {
    /* Robust loader that can handle very long lines (long URLs with large
       query strings). Uses a dynamically growing buffer to read one logical
       line at a time. */

    char *line = NULL;
    size_t cap = 0;
    while (1) {
        /* Ensure buffer exists */
        if (line == NULL) {
            cap = 8192;
            line = (char *)malloc(cap);
            if (!line) break;
            line[0] = '\0';
        }

        /* Determine how much space remains and read into it */
        size_t len = strlen(line);
        size_t avail = cap - len;
        if (avail < 2) {
            /* Need at least space for one char + NUL */
            size_t newcap = cap * 2;
            char *tmp = (char *)realloc(line, newcap);
            if (!tmp) { free(line); line = NULL; cap = 0; break; }
            line = tmp; cap = newcap; len = strlen(line); avail = cap - len;
        }

        char *res = fgets(line + len, (int)avail, f);
        if (!res) {
            if (feof(f)) {
                if (len == 0) break; /* clean EOF */
                /* EOF after a partial line: process what we have */
            } else {
                /* I/O error: abort parsing */
                free(line); line = NULL; cap = 0; break;
            }
        } else {
            /* If we read data but didn't encounter a newline and the buffer
               was filled, grow and continue reading the logical line. */
            len = strlen(line);
            if (len > 0 && line[len - 1] != '\n' && !feof(f)) {
                /* Buffer filled without newline => enlarge and keep reading */
                size_t newcap = cap * 2;
                char *tmp = (char *)realloc(line, newcap);
                if (!tmp) { free(line); line = NULL; cap = 0; break; }
                line = tmp; cap = newcap;
                continue; /* continue reading into enlarged buffer */
            }
        }

        /* Strip trailing CR/LF. Works in both Windows and Unix */
        line[strcspn(line, "\r\n")] = 0;

        if (skip_lines > 0) {
            skip_lines--;
            line[0] = '\0';
            continue;
        }

        Download *d = (Download *)calloc(1, sizeof(Download));
        if (!d) break;

        char *p = line;
        char *fields[DB_FIELD_COUNT];
        for (int i = 0; i < DB_FIELD_COUNT; i++) {
            fields[i] = p;
            if (p) {
                p = strchr(p, '\t');
                if (p) { *p = '\0'; p++; }
            }
        }

        /* If we didn't find at least the first 11 fields, skip the line */
        if (!fields[10]) {
            free(d);
            line[0] = '\0'; /* reset without realloc */
            continue;
        }

        d->status.id = g_mgr.next_id++; // assign fresh sequential ID
        /* field[1] is the URL that was actually fetched.  field[11] holds the
           user-entered page URL in the v2 layout, but in the legacy 12-field
           layout it held a duplicate of the URL, so it is only adopted as the
           page URL when it differs from the fetched URL. */
        {
            const char *fetched_url = fields[1];
            const char *page_url = fields[11];
            strncpy(d->url, fetched_url, sizeof(d->url)-1);
            d->url[sizeof(d->url)-1] = '\0';
            if (page_url && page_url[0] != '\0' && strcmp(page_url, fetched_url) != 0)
                strncpy(d->original_url, page_url, sizeof(d->original_url)-1);
            else
                strncpy(d->original_url, fetched_url, sizeof(d->original_url)-1);
            d->original_url[sizeof(d->original_url)-1] = '\0';
        }
        strncpy(d->output_dir, fields[2], sizeof(d->output_dir)-1);
        d->output_dir[sizeof(d->output_dir)-1] = '\0';
        strncpy(d->status.filename, fields[3], sizeof(d->status.filename)-1);
        d->status.filename[sizeof(d->status.filename)-1] = '\0';
        d->status.state = (DownloadState)atoi(fields[4]);
        d->status.progress = atof(fields[5]);
        d->status.speed_bps = atof(fields[6]);
        d->status.total_bytes = atoll(fields[7]);
        d->status.downloaded_bytes = atoll(fields[8]);
        d->status.start_time = (time_t)atoll(fields[9]);
        d->status.end_time = (time_t)atoll(fields[10]);
        /* Request metadata is only present in the v2 layout.  Restoring it
           lets a queued item resume with the headers/cookies it needs. */
        if (fields[12]) {
            strncpy(d->extra_headers, fields[12], sizeof(d->extra_headers)-1);
            d->extra_headers[sizeof(d->extra_headers)-1] = '\0';
        }
        if (fields[13]) {
            strncpy(d->post_data, fields[13], sizeof(d->post_data)-1);
            d->post_data[sizeof(d->post_data)-1] = '\0';
        }
        if (fields[14]) {
            snprintf(d->cookies.path, sizeof(d->cookies.path), "%s", fields[14]);
        }
        if (fields[15]) {
            int format = atoi(fields[15]);
            if (format == COOKIE_EXPORT_TXT || format == COOKIE_EXPORT_JSON)
                d->cookies.format = (CookieFormat)format;
        }

        /* SAFETY: Reset active states so they can be resumed. */
        if (d->status.state == DOWNLOAD_STATE_RUNNING || 
            d->status.state == DOWNLOAD_STATE_QUEUED) {
            
            d->status.state = DOWNLOAD_STATE_QUEUED;
            
            /* TASK 2: Sync size with file on disk if it exists */
            if (d->status.filename[0] != '\0') {
                char local_path[2048];
                const char *sep = "";
                size_t dlen = strlen(d->output_dir);
                if (dlen > 0) {
                    char last = d->output_dir[dlen - 1];
                    if (last != '/' && last != '\\') sep = "/";
                }
                snprintf(local_path, sizeof(local_path), "%s%s%s", d->output_dir, sep, d->status.filename);
#ifdef _WIN32
                struct _stat64 st;
#else
                struct stat st;
#endif
                if (dm_stat_utf8(local_path, &st) == 0) {
                    d->status.downloaded_bytes = (int64_t)st.st_size;
                    if (d->status.total_bytes > 0) {
                        d->status.progress = (100.0 * (double)st.st_size) / (double)d->status.total_bytes;
                    }
                } else {
                    d->status.downloaded_bytes = 0;
                    d->status.progress = 0.0;
                }
            }
        }

        /* Resume provenance: the stored byte count is what this download is
           known to have written.  perform_download() only resumes from a file
           whose current size matches it, so an unrelated file that happens to
           share the name is never appended to or accepted as complete.  This
           is captured before the on-disk sync below, so a replaced or
           truncated file cannot be adopted just by matching the new size. */
        d->resume_bytes = d->status.downloaded_bytes;

        if (d->status.id >= g_mgr.next_id) g_mgr.next_id = d->status.id + 1;

        d->next = g_mgr.list;
        g_mgr.list = d;

        line[0] = '\0'; /* reset without realloc */
    }

    free(line);
}

static void db_load(const char *path) {
    /* Open in text mode so CRLF is normalized on Windows. We still
       defensively strip CR/LF later to be robust on all platforms. */
    FILE *f = fopen_utf8(path, "r");
    if (!f) return;
    db_load_file(f, 0);
    fclose(f);
}

/* Restore completed-download history written by db_save_and_archive().
   The archive is stored oldest-first, so only its newest records are parsed
   to keep startup memory bounded. */
static void db_load_archive(void) {
    gzFile in = gzopen(ARCHIVE_PATH, "rb");
    FILE *tmp;
    char buf[16384];
    long total = 0;
    int n;

    if (!in) return;
    tmp = tmpfile();
    if (!tmp) { gzclose(in); return; }

    while ((n = gzread(in, buf, sizeof(buf))) > 0) {
        int k;
        fwrite(buf, 1, (size_t)n, tmp);
        for (k = 0; k < n; k++) if (buf[k] == '\n') total++;
    }
    gzclose(in);

    rewind(tmp);
    db_load_file(tmp, (total > ARCHIVE_MAX_RECORDS) ? (total - ARCHIVE_MAX_RECORDS) : 0);
    fclose(tmp);
}

/* ------------------------------------------------------------------ */
/* Worker thread                                                        */
/* ------------------------------------------------------------------ */
/* A download removed while still queued is released here: perform_download()
   returns early on the stop flag and never reaches its own free path, so
   without this the node would leak and its GUI row would never be deleted. */
static int collect_removed_download(int id) {
    Download *victim = NULL;
    ProgressUpdate upd;

    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *it = g_mgr.list; it; it = it->next) {
        if (it->status.id == id && it->marked_for_removal && it->worker_refs == 0) {
            victim = it;
            break;
        }
    }
    if (victim) {
        Download **prev = &g_mgr.list;
        while (*prev && *prev != victim) prev = &(*prev)->next;
        if (*prev) *prev = victim->next;
        memset(&upd, 0, sizeof(upd));
        upd.status = victim->status;
        upd.status.speed_bps = 0.0;
        upd.marked_for_removal = 1;
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);

    if (victim) {
        curl_slist_free_all(victim->browser_cookies);
        free(victim);
        gui_dispatch_update(&upd);
        return 1;
    }
    return 0;
}

static void *worker_thread(void *arg) {
    (void)arg;
    URLTask task;
    while (task_queue_pop(&g_mgr.queue, &task)) {
        Download *d = NULL;
        ludo_mutex_lock(&g_mgr.list_mutex);
        for (Download *it = g_mgr.list; it; it = it->next) {
            if (it->status.id == task.download_id) {
                d = it;
                break;
            }
        }
        ludo_mutex_unlock(&g_mgr.list_mutex);
        if (!d) continue;
        if (task.is_resume_task && d->status.state != DOWNLOAD_STATE_QUEUED) {
            collect_removed_download(task.download_id);
            continue;
        }

        /* Mark the item as owned by a worker for the duration of the
           transfer.  Removal consults this flag instead of the displayed
           state, because a paused item is still inside perform_download and
           must not be freed underneath it. */
        ludo_mutex_lock(&g_mgr.list_mutex);
        d->worker_refs++;
        ludo_mutex_unlock(&g_mgr.list_mutex);

        perform_download(d);

        /* perform_download() no longer frees the node; it leaves reclamation to
           this function so the reference count can be dropped safely first. */
        ludo_mutex_lock(&g_mgr.list_mutex);
        d->worker_refs--;
        ludo_mutex_unlock(&g_mgr.list_mutex);

        collect_removed_download(task.download_id);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

int download_manager_init(int num_workers, const char *output_dir) {
    const LudoConfig *cfg = ludo_config_get();
    CURLcode curl_init_res;

    dm_log_init();
    dm_log("[init] num_workers=%d  output_dir=%s",
           num_workers, output_dir ? output_dir : "(null -> ./downloads/)");

    memset(&g_mgr, 0, sizeof(g_mgr));
    g_mgr.next_id     = 1;
    g_mgr.num_workers = num_workers;
    g_mgr.running     = 1;

    strncpy(g_mgr.output_dir, output_dir ? output_dir : "./downloads/",
            sizeof(g_mgr.output_dir) - 1);

    ludo_mutex_init(&g_mgr.list_mutex);
    if (task_queue_init(&g_mgr.queue, cfg ? cfg->download_queue_capacity : 256) != 0) {
        dm_log("[init] failed to initialise download queue");
        ludo_mutex_destroy(&g_mgr.list_mutex);
        memset(&g_mgr, 0, sizeof(g_mgr));
        dm_log_close();
        return 0;
    }

    curl_init_res = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl_init_res != CURLE_OK) {
        dm_log("[init] curl_global_init failed: %s", curl_easy_strerror(curl_init_res));
        task_queue_destroy(&g_mgr.queue);
        ludo_mutex_destroy(&g_mgr.list_mutex);
        memset(&g_mgr, 0, sizeof(g_mgr));
        dm_log_close();
        return 0;
    }
    g_mgr.initialized  = 1;
    {
        const curl_version_info_data *vi = curl_version_info(CURLVERSION_NOW);
        dm_log("[init] curl encodings: zlib=%s zstd=%s brotli=%s",
               (vi && (vi->features & CURL_VERSION_LIBZ)) ? "on" : "off",
#ifdef CURL_VERSION_ZSTD
               (vi && (vi->features & CURL_VERSION_ZSTD)) ? "on" : "off",
#else
               "N/A",
#endif
#ifdef CURL_VERSION_BROTLI
               (vi && (vi->features & CURL_VERSION_BROTLI)) ? "on" : "off");
#else
               "N/A");
#endif
    }

    ludo_mutex_init(&g_mgr.share_mutex);
    g_mgr.share = curl_share_init();
    if (g_mgr.share) {
        curl_share_setopt(g_mgr.share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
        curl_share_setopt(g_mgr.share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
        curl_share_setopt(g_mgr.share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
        curl_share_setopt(g_mgr.share, CURLSHOPT_LOCKFUNC, share_lock_cb);
        curl_share_setopt(g_mgr.share, CURLSHOPT_UNLOCKFUNC, share_unlock_cb);
        curl_share_setopt(g_mgr.share, CURLSHOPT_USERDATA, &g_mgr.share_mutex);
        dm_log("[init] curl_share init OK (DNS + SSL + CONNECT)");
    } else {
        dm_log("[init] curl_share init failed");
    }

    /* Restore previous session */
    dm_log("[init] loading db: %s", DB_PATH);
    db_load(DB_PATH);
    db_load_archive();
    dm_log("[init] db loaded");

    /* At startup, notify the GUI only about tasks that are not completed
       so the UI doesn't re-display finished entries. */
    {
        int snapshot_count = 0;
        int capacity = 0;
        ProgressUpdate *snapshot = NULL;
        ludo_mutex_lock(&g_mgr.list_mutex);
        for (Download *d = g_mgr.list; d; d = d->next)
            if (d->status.state != DOWNLOAD_STATE_COMPLETED) capacity++;
        if (capacity > 0)
            snapshot = (ProgressUpdate *)calloc((size_t)capacity, sizeof(*snapshot));
        if (snapshot) {
            for (Download *d = g_mgr.list; d && snapshot_count < capacity; d = d->next) {
                if (d->status.state == DOWNLOAD_STATE_COMPLETED) continue;
                snapshot[snapshot_count].status = d->status;
                snapshot_count++;
            }
        }
        ludo_mutex_unlock(&g_mgr.list_mutex);
        for (int i = 0; i < snapshot_count; i++) {
            gui_dispatch_update(&snapshot[i]);
        }
        free(snapshot);
    }

    g_mgr.workers = (ludo_thread_t *)calloc((size_t)num_workers,
                                            sizeof(ludo_thread_t));
    if (!g_mgr.workers) {
        g_mgr.num_workers = 0;
        dm_log("[init] failed to allocate worker handles");
        return 1;
    }
    for (int i = 0; i < num_workers; i++) {
        if (ludo_thread_create(&g_mgr.workers[i], worker_thread, NULL) != 0) {
            g_mgr.num_workers = i;
            dm_log("[init] failed to start worker %d", i);
            break;
        }
    }
    return 1;
}

void download_manager_prepare_for_shutdown(void) {
    int paused_count = 0;

    if (!g_mgr.initialized) return;

    ludo_mutex_lock(&g_mgr.list_mutex);
    if (g_mgr.shutting_down) {
        ludo_mutex_unlock(&g_mgr.list_mutex);
        return;
    }

    g_mgr.shutting_down = 1;
    for (Download *d = g_mgr.list; d; d = d->next) {
        if (d->status.state == DOWNLOAD_STATE_RUNNING || d->status.state == DOWNLOAD_STATE_QUEUED) {
            d->status.state = DOWNLOAD_STATE_PAUSED;
            d->status.speed_bps = 0.0;
            d->stop_requested = 1;
            sync_download_size_from_disk(d);
            paused_count++;
            continue;
        }

        if (d->status.state == DOWNLOAD_STATE_PAUSED) {
            d->status.speed_bps = 0.0;
            d->stop_requested = 1;
            sync_download_size_from_disk(d);
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);

    if (paused_count > 0) {
        gui_log(LOG_INFO, "Closing app: pausing %d active download(s) and saving progress.", paused_count);
    }
}

void download_manager_shutdown(void) {
    if (!g_mgr.initialized || g_mgr.shutdown_complete) {
        dm_log_close();
        return;
    }

    dm_log("[shutdown] begin");
    download_manager_prepare_for_shutdown();
    task_queue_shutdown(&g_mgr.queue);
    for (int i = 0; i < g_mgr.num_workers; i++) {
        ludo_thread_join(g_mgr.workers[i]);
    }
    free(g_mgr.workers);
    g_mgr.workers = NULL;

    /* Persist current download list, then archive if large */
    db_save_and_archive();

    /* Free download list */
    ludo_mutex_lock(&g_mgr.list_mutex);
    Download *it = g_mgr.list;
    while (it) {
        Download *next = it->next;
        curl_slist_free_all(it->browser_cookies);
        free(it);
        it = next;
    }
    g_mgr.list = NULL;
    ludo_mutex_unlock(&g_mgr.list_mutex);

    task_queue_destroy(&g_mgr.queue);
    ludo_mutex_destroy(&g_mgr.list_mutex);
    if (g_mgr.share) {
        curl_share_cleanup(g_mgr.share);
        g_mgr.share = NULL;
    }
    ludo_mutex_destroy(&g_mgr.share_mutex);
    curl_global_cleanup();
    g_mgr.shutdown_complete = 1;
    g_mgr.initialized = 0;
    dm_log("[shutdown] complete");
    dm_log_close();
}

/* Normalize URL by percent-encoding unencoded spaces and unsafe characters in the path.
 * Preserves already-encoded sequences (%XX) and the scheme/host parts. */
static void url_normalize(const char *src, char *dst, size_t dst_sz) {
    if (!src || !dst || dst_sz < 1) {
        if (dst && dst_sz > 0) dst[0] = '\0';
        return;
    }

    const char *scheme_end = strstr(src, "://");
    if (!scheme_end) {
        /* No scheme; just copy as-is */
        strncpy(dst, src, dst_sz - 1);
        dst[dst_sz - 1] = '\0';
        return;
    }

    /* Find start of path: first '/' after the scheme */
    const char *path_start = strchr(scheme_end + 3, '/');
    if (!path_start) {
        /* No path component, just copy as-is */
        strncpy(dst, src, dst_sz - 1);
        dst[dst_sz - 1] = '\0';
        return;
    }

    size_t scheme_host_len = (size_t)(path_start - src);

    /* Copy scheme and host unchanged */
    if (scheme_host_len >= dst_sz) scheme_host_len = dst_sz - 1;
    memcpy(dst, src, scheme_host_len);
    size_t dst_pos = scheme_host_len;

    /* Encode path component */
    const char *src_pos = path_start;
    while (*src_pos && dst_pos + 1 < dst_sz) {
        unsigned char ch = (unsigned char)*src_pos;

        /* Check if this is already a %XX sequence */
        if (ch == '%' && src_pos[1] && src_pos[2] &&
            dm_hex_value((unsigned char)src_pos[1]) >= 0 &&
            dm_hex_value((unsigned char)src_pos[2]) >= 0) {
            /* Already encoded; copy %XX as-is */
            if (dst_pos + 3 < dst_sz) {
                dst[dst_pos++] = ch;
                dst[dst_pos++] = src_pos[1];
                dst[dst_pos++] = src_pos[2];
                src_pos += 3;
                continue;
            } else {
                break;
            }
        }

        /* Encode unsafe characters */
        if (ch == ' ' || ch == '{' || ch == '}' || ch == '|' || ch == '\\' ||
            ch == '^' || ch == '`' || ch == '<' || ch == '>' || ch == '"' ||
            (ch < 32) || (ch >= 127)) {
            /* Percent-encode this character */
            if (dst_pos + 3 < dst_sz) {
                dst[dst_pos++] = '%';
                dst[dst_pos++] = "0123456789ABCDEF"[(ch >> 4) & 0x0F];
                dst[dst_pos++] = "0123456789ABCDEF"[ch & 0x0F];
                src_pos++;
            } else {
                break;
            }
        } else {
            /* Safe character; copy as-is */
            dst[dst_pos++] = ch;
            src_pos++;
        }
    }

    dst[dst_pos] = '\0';
}

static int download_manager_add_impl(const char *url, const char *output_dir,
                                     DownloadMode mode, const char *original_url,
                                     const char *hint_filename, const char *extra_headers,
                                     const char *post_data, const CookieSource *cookies,
                                     struct curl_slist *browser_cookies,
                                     DownloadAddResult *result)
{
    (void)mode; /* DOWNLOAD_NOW vs DOWNLOAD_QUEUE handled via queue order */
    Download *d;
    URLTask task;
    ProgressUpdate upd;

    if (result) memset(result, 0, sizeof(*result));
    if (!url || url[0] == '\0') {
        curl_slist_free_all(browser_cookies);
        return -1;
    }

    d = (Download *)calloc(1, sizeof(Download));
    if (!d) {
        curl_slist_free_all(browser_cookies);
        return -1;
    }

    ludo_mutex_lock(&g_mgr.list_mutex);
    if (g_mgr.shutting_down) {
        ludo_mutex_unlock(&g_mgr.list_mutex);
        curl_slist_free_all(browser_cookies);
        free(d);
        return -1;
    }

    d->status.id = g_mgr.next_id++;
    /* Normalize URL to percent-encode unencoded spaces and unsafe characters */
    url_normalize(url, d->url, sizeof(d->url));
    /* Preserve the original user-supplied URL so redirects or plugin-resolved
       mirror URLs do not overwrite what the user entered. */
    if (original_url && original_url[0] != '\0')
        strncpy(d->original_url, original_url, sizeof(d->original_url) - 1);
    else
        strncpy(d->original_url, url, sizeof(d->original_url) - 1);
    d->original_url[sizeof(d->original_url) - 1] = '\0';
    dm_log("[add] url=%s", d->url);
    dm_log("[add] original_url=%s", d->original_url);
    if (output_dir && output_dir[0] != '\0')
        strncpy(d->output_dir, output_dir, sizeof(d->output_dir) - 1);
    else
        strncpy(d->output_dir, g_mgr.output_dir, sizeof(d->output_dir) - 1);
    if (hint_filename && hint_filename[0] != '\0') {
        char safe[sizeof(d->status.filename)];
        decode_filename_component(hint_filename, safe, sizeof(safe));
        strncpy(d->status.filename, safe, sizeof(d->status.filename) - 1);
    } else
        filename_from_url(url, d->status.filename, sizeof(d->status.filename));
    d->status.filename[sizeof(d->status.filename) - 1] = '\0';
    if (extra_headers && extra_headers[0] != '\0')
        strncpy(d->extra_headers, extra_headers, sizeof(d->extra_headers) - 1);
    if (post_data && post_data[0] != '\0')
        strncpy(d->post_data, post_data, sizeof(d->post_data) - 1);
    if (cookies) d->cookies = *cookies;
    d->browser_cookies = browser_cookies;
    d->status.state = DOWNLOAD_STATE_QUEUED;
    d->status.start_time = time(NULL);
    d->next = g_mgr.list;
    g_mgr.list = d;
    ludo_mutex_unlock(&g_mgr.list_mutex);

    memset(&upd, 0, sizeof(upd));
    upd.status.id = d->status.id;
    upd.status.state = DOWNLOAD_STATE_QUEUED;
    upd.status.progress = 0.0;
    strncpy(upd.status.filename, d->status.filename, sizeof(upd.status.filename) - 1);
    gui_dispatch_update(&upd);

    /* When the caller wants preflight data (result != NULL), perform a
       synchronous HEAD request so we can return the real server HTTP status
       code.  Plugins rely on checking status == 200 to determine whether the
       server accepted the URL.  The result is cached on the Download so the
       worker thread skips a redundant HEAD request when it later calls
       perform_download(). */
    if (result) {
        HeaderCtx hctx;
        memset(&hctx, 0, sizeof(hctx));
        hctx.download_id = d->status.id;
        probe_download_head(d->url, &hctx, &d->cookies);

        ludo_mutex_lock(&g_mgr.list_mutex);
        d->has_preflight            = 1;
        d->preflight_status_code    = hctx.response_code;
        d->preflight_content_length = hctx.content_length;
        if (hctx.has_filename) {
            strncpy(d->preflight_filename, hctx.filename,
                    sizeof(d->preflight_filename) - 1);
            d->preflight_filename[sizeof(d->preflight_filename) - 1] = '\0';
            strncpy(d->status.filename, hctx.filename,
                    sizeof(d->status.filename) - 1);
            d->status.filename[sizeof(d->status.filename) - 1] = '\0';
        }
        ludo_mutex_unlock(&g_mgr.list_mutex);

        result->id          = d->status.id;
        result->status_code = hctx.response_code;
        (void)build_download_path(d, result->output_path, sizeof(result->output_path));
    }

    memset(&task, 0, sizeof(task));
    task.download_id = d->status.id;
    strncpy(task.url, d->url, sizeof(task.url) - 1);
    strncpy(task.output_dir, d->output_dir, sizeof(task.output_dir) - 1);
    task_queue_push_task(&g_mgr.queue, &task);
    return d->status.id;
}

int download_manager_add(const char *url, const char *output_dir, DownloadMode mode,
                         const char *original_url, const char *hint_filename,
                         const char *extra_headers, const char *post_data,
                         const CookieSource *cookies, DownloadAddResult *result) {
    return download_manager_add_impl(url, output_dir, mode, original_url, hint_filename,
                                     extra_headers, post_data, cookies, NULL, result);
}

int download_manager_add_browser(const char *url, const char *original_url,
                                 const char *extra_headers, const char *post_data,
                                 struct curl_slist *browser_cookies) {
    return download_manager_add_impl(url, download_manager_get_output_dir(), DOWNLOAD_NOW,
                                     original_url, NULL, extra_headers, post_data, NULL,
                                     browser_cookies, NULL);
}

bool download_manager_pause(int id) {
    bool result = false;
    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *d = g_mgr.list; d; d = d->next) {
        if (d->status.id == id && (d->status.state == DOWNLOAD_STATE_RUNNING || d->status.state == DOWNLOAD_STATE_QUEUED)) {
            d->status.state = DOWNLOAD_STATE_PAUSED;
            d->status.speed_bps = 0.0;
            d->stop_requested = 1;
            gui_log(LOG_INFO, "Download id=%d marked as paused", d->status.id);
            result = true;
            break;
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);
    return result;
}

bool download_manager_resume(int id) {
    bool result = false;
    int task_id = -1;
    ProgressUpdate upd;

    ludo_mutex_lock(&g_mgr.list_mutex);
    if (g_mgr.shutting_down) {
        ludo_mutex_unlock(&g_mgr.list_mutex);
        return false;
    }
    for (Download *d = g_mgr.list; d; d = d->next) {
        if (d->status.id == id && (d->status.state == DOWNLOAD_STATE_PAUSED || d->status.state == DOWNLOAD_STATE_FAILED)) {
            d->status.state = DOWNLOAD_STATE_QUEUED;
            d->status.speed_bps = 0.0;
            d->stop_requested = 0;
            gui_log(LOG_INFO, "Resuming %s", d->status.filename);
            result = true;
            task_id = d->status.id;
            memset(&upd, 0, sizeof(upd));
            upd.status = d->status;
            break;
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);

    if (task_id >= 0) {
        /* Push task and notify GUI outside the lock to avoid deadlock */
        URLTask task;
        memset(&task, 0, sizeof(task));
        task.download_id = task_id;
        task.is_resume_task = 1;
        task_queue_push_task(&g_mgr.queue, &task);
        gui_dispatch_update(&upd);
    }
    return result;
}

bool download_manager_remove(int id) {
    bool result = false;
    ProgressUpdate final_upd;
    int dispatch_final = 0;

    ludo_mutex_lock(&g_mgr.list_mutex);
    Download **prev = &g_mgr.list;
    while (*prev) {
        if ((*prev)->status.id == id) {
            Download *target = *prev;
            
            /* If a worker thread is inside perform_download() for this item,
               defer the free().  The state is deliberately not used as the
               ownership test: a paused item still has a live worker holding
               its pointer, so freeing it here would be a use-after-free. */
            if (target->worker_refs > 0) {

                target->status.state = DOWNLOAD_STATE_PAUSED; /* Forces curl to abort */
                target->status.speed_bps = 0.0;
                target->stop_requested = 1;
                target->marked_for_removal = 1;               /* Tells worker to free it */
                gui_log(LOG_INFO, "Removing %s for garbage collection.", target->status.filename);
                result = true;
            } else {
                /* Safe to delete immediately.  Capture data before free() so we
                 * can dispatch the final GUI notification outside the lock. */
                memset(&final_upd, 0, sizeof(final_upd));
                final_upd.status             = target->status;
                final_upd.marked_for_removal = 1;
                dispatch_final = 1;

                *prev = target->next;
                gui_log(LOG_INFO, "%s removed", target->status.filename);
                curl_slist_free_all(target->browser_cookies);
                free(target);
                result = true;
            }
            break;
        }
        prev = &(*prev)->next;
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);

    /* Notify the GUI outside the lock; gui_on_progress will delete the row. */
    if (dispatch_final)
        gui_dispatch_update(&final_upd);

    return result;
}

Download *download_manager_get_list(void) {
    return g_mgr.list; /* caller should hold list_mutex before reading */
}

int download_manager_has_active(void) {
    int active = 0;
    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *d = g_mgr.list; d; d = d->next) {
        if (d->status.state == DOWNLOAD_STATE_RUNNING ||
            d->status.state == DOWNLOAD_STATE_QUEUED) {
            active = 1;
            break;
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);
    return active;
}

void download_manager_set_progress_cb(progress_callback_t cb, void *user_data) {
    g_mgr.progress_cb      = cb;
    g_mgr.progress_cb_data = user_data;
}

const char *download_manager_get_output_dir(void) {
    return g_mgr.output_dir;
}

void download_manager_set_output_dir(const char *output_dir) {
    if (!output_dir || output_dir[0] == '\0') return;

    ludo_mutex_lock(&g_mgr.list_mutex);
    strncpy(g_mgr.output_dir, output_dir, sizeof(g_mgr.output_dir) - 1);
    g_mgr.output_dir[sizeof(g_mgr.output_dir) - 1] = '\0';
    ludo_mutex_unlock(&g_mgr.list_mutex);
}

CURLSH *download_manager_get_share(void) {
    return g_mgr.share;
}

int download_manager_find_status(int id, DownloadStatus *out) {
    int found = 0;
    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *d = g_mgr.list; d; d = d->next) {
        if (d->status.id == id) { *out = d->status; found = 1; break; }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);
    return found;
}

int download_manager_get_path(int id, char *out, size_t out_sz) {
    int found = 0;
    if (!out || out_sz == 0) return 0;
    out[0] = '\0';
    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *d = g_mgr.list; d; d = d->next) {
        if (d->status.id == id) {
            /* build_download_path reports truncation directly, so a partial
               name is never handed to the caller. */
            found = build_download_path(d, out, out_sz) && out[0] != '\0';
            if (!found) out[0] = '\0';
            break;
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);
    return found;
}

int download_manager_snapshot(DownloadStatus *out, int max) {
    int count = 0;
    if (!out || max <= 0) return 0;
    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *d = g_mgr.list; d && count < max; d = d->next)
        out[count++] = d->status;
    ludo_mutex_unlock(&g_mgr.list_mutex);
    return count;
}

void download_manager_sync_ui(void) {
    int snapshot_count = 0;
    int capacity = 0;
    ProgressUpdate *snapshot = NULL;
    ludo_mutex_lock(&g_mgr.list_mutex);
    for (Download *d = g_mgr.list; d; d = d->next)
        if (d->status.state != DOWNLOAD_STATE_COMPLETED) capacity++;
    if (capacity > 0)
        snapshot = (ProgressUpdate *)calloc((size_t)capacity, sizeof(*snapshot));
    if (snapshot) {
        for (Download *d = g_mgr.list; d && snapshot_count < capacity; d = d->next) {
            if (d->status.state == DOWNLOAD_STATE_COMPLETED) continue;
            snapshot[snapshot_count].status = d->status;
            snapshot_count++;
        }
    }
    ludo_mutex_unlock(&g_mgr.list_mutex);
    for (int i = 0; i < snapshot_count; i++) {
        gui_dispatch_update(&snapshot[i]);
    }
    free(snapshot);
}
