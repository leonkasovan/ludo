#include "http_module.h"
#include "dm_log.h"
#include "thread_queue.h"
#include "download_manager.h"
#include "platform_utils.h"

#ifndef BUILD_CONSOLE
#include "gui.h"
#include "ui.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#include <lua.h>
#include <lauxlib.h>
#include <curl/curl.h>

#ifdef DEBUG
static bool mentions_cookie(const char *data, size_t size) {
    for (size_t i = 0; i + 6 <= size; i++) {
        const char *word = "cookie";
        size_t j = 0;
        while (j < 6 && tolower((unsigned char)data[i + j]) == word[j]) j++;
        if (j == 6) return true;
    }
    return false;
}

static int curl_shared_debug_cb(CURL *handle, curl_infotype type,
                                 char *data, size_t size, void *userp)
{
    (void)handle;
    const char *tag = (const char *)userp;
    if (!tag) tag = "curl";
    if (type == CURLINFO_HEADER_OUT || type == CURLINFO_HEADER_IN) {
        size_t start = 0;
        const char *dir = (type == CURLINFO_HEADER_OUT) ? ">" : "<";
        while (start < size) {
            size_t end = start;
            while (end < size && data[end] != '\r' && data[end] != '\n') end++;
            if (end > start && !mentions_cookie(data + start, end - start))
                dm_log("[%s %s] %.*s", tag, dir, (int)(end - start), data + start);
            while (end < size && (data[end] == '\r' || data[end] == '\n')) end++;
            start = end;
        }
        return 0;
    }
    if (type != CURLINFO_TEXT || mentions_cookie(data, size)) return 0;
    char buf[256];
    size_t n = size < sizeof(buf) - 1 ? size : sizeof(buf) - 1;
    memcpy(buf, data, n);
    while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r')) n--;
    buf[n] = '\0';
    if (n > 0) dm_log("[%s] %s", tag, buf);
    return 0;
}
#endif

void curl_setup_accept_encoding(CURL *curl) {
    char ae[64];
    const curl_version_info_data *vi = curl_version_info(CURLVERSION_NOW);
    int n = snprintf(ae, sizeof(ae), "gzip, deflate");
#ifdef CURL_VERSION_BROTLI
    if (vi && (vi->features & CURL_VERSION_BROTLI))
        n += snprintf(ae + n, sizeof(ae) - n, ", br");
#endif
#ifdef CURL_VERSION_ZSTD
    if (vi && (vi->features & CURL_VERSION_ZSTD))
        n += snprintf(ae + n, sizeof(ae) - n, ", zstd");
#endif
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ae);
}

#ifdef DEBUG
void curl_setup_debug(CURL *curl, const char *tag) {
    curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
    curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION, curl_shared_debug_cb);
    curl_easy_setopt(curl, CURLOPT_DEBUGDATA, (void *)tag);
}
#else
void curl_setup_debug(CURL *curl, const char *tag) {
    (void)curl; (void)tag;
}
#endif

/* ------------------------------------------------------------------ */
/* Per-Lua-state session data (stored as a light userdata in registry) */
/* ------------------------------------------------------------------ */

#define HTTP_SESSION_KEY "ludo.http.session"

/* Maximum response body buffered in memory (8 MB) */
#define HTTP_MAX_BODY (8 * 1024 * 1024)

typedef struct {
    HttpCookieContext cookies;
    char  last_url[4096];   /* final URL after redirects             */
} HttpSession;

/* ------------------------------------------------------------------ */
/* Dynamic string buffer for curl write callback                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    int    overflow; /* set to 1 if body exceeded HTTP_MAX_BODY     */
} StrBuf;

static int strbuf_append(StrBuf *b, const char *src, size_t n) {
    if (b->overflow) return 0;
    if (b->len + n + 1 > HTTP_MAX_BODY) {
        b->overflow = 1;
        return 0;
    }
    if (b->len + n + 1 > b->cap) {
        size_t new_cap = (b->cap == 0) ? 4096 : b->cap * 2;
        while (new_cap < b->len + n + 1) new_cap *= 2;
        char *tmp = (char *)realloc(b->data, new_cap);
        if (!tmp) return 0;
        b->data = tmp;
        b->cap  = new_cap;
    }
    memcpy(b->data + b->len, src, n);
    b->len       += n;
    b->data[b->len] = '\0';
    return 1;
}

static void strbuf_free(StrBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len  = 0;
    b->cap  = 0;
}

/* ------------------------------------------------------------------ */
/* curl callbacks                                                       */
/* ------------------------------------------------------------------ */

static size_t curl_write_body(char *ptr, size_t size, size_t nmemb, void *ud) {
    StrBuf *buf = (StrBuf *)ud;
    size_t total = size * nmemb;

    /* Claiming bytes we did not store would hand the caller a truncated body
       with an HTTP 200 status.  Returning a short count makes curl abort the
       transfer so the size limit surfaces as a real error. */
    if (!strbuf_append(buf, ptr, total)) return 0;
    return total;
}

/* Build the error message for a transfer that failed, preferring the body
   size limit when the buffer overflowed. */
static void http_body_error_text(const StrBuf *body, CURLcode res, char *out, size_t out_sz) {
    if (body && body->overflow)
        snprintf(out, out_sz, "response body exceeds the %d MB in-memory limit",
                 (int)(HTTP_MAX_BODY / (1024 * 1024)));
    else
        snprintf(out, out_sz, "%s", curl_easy_strerror(res));
}

static size_t curl_write_file(char *ptr, size_t size, size_t nmemb, void *ud) {
    FILE *fp = (FILE *)ud;
    if (!fp) return 0;
    return fwrite(ptr, size, nmemb, fp);
}

static size_t curl_write_headers(char *ptr, size_t size, size_t nmemb, void *ud) {
    StrBuf *buf = (StrBuf *)ud;
    size_t total = size * nmemb;
    strbuf_append(buf, ptr, total);
    return total;
}

/* ------------------------------------------------------------------ */
/* Helpers                                                              */
/* ------------------------------------------------------------------ */

static HttpSession *get_session(lua_State *L) {
    lua_pushlightuserdata(L, (void *)HTTP_SESSION_KEY);
    lua_gettable(L, LUA_REGISTRYINDEX);
    HttpSession *s = (HttpSession *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return s;
}

/*
 * Apply the options table (at stack index `opts_idx`) to `curl`.
 * Pushes a struct curl_slist* for custom headers (caller must free it).
 */
/* A GUI async callback can run on a different thread from plugin dispatch.
   Keep their file choices separate even when both use the same Lua state. */
static _Thread_local HttpCookieScope *current_cookie_scope;

static HttpCookieContext *get_cookie_context(lua_State *L) {
    for (HttpCookieScope *scope = current_cookie_scope; scope; scope = scope->previous)
        if (scope->state == L) return &scope->context;
    HttpSession *session = get_session(L);
    return session ? &session->cookies : NULL;
}

static struct curl_slist *apply_options(lua_State *L, CURL *curl, int opts_idx,
                                      const CookieSource *source) {
    struct curl_slist *headers = NULL;

    if (opts_idx == 0 || lua_type(L, opts_idx) != LUA_TTABLE) {
        curl_apply_cookie_source(curl, source);
        return NULL;
    }

    /* user_agent */
    lua_getfield(L, opts_idx, "user_agent");
    if (lua_isstring(L, -1))
        curl_easy_setopt(curl, CURLOPT_USERAGENT, lua_tostring(L, -1));
    lua_pop(L, 1);

    /* follow_redirects (default true) */
    lua_getfield(L, opts_idx, "follow_redirects");
    int follow = lua_isnil(L, -1) ? 1 : lua_toboolean(L, -1);
    lua_pop(L, 1);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, (long)follow);
    if (follow) curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);

    /* timeout */
    lua_getfield(L, opts_idx, "timeout");
    if (lua_isnumber(L, -1))
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)lua_tonumber(L, -1));
    lua_pop(L, 1);

    /* http_version (optional): numeric 1 => HTTP/1.1, 2 => HTTP/2.0 */
    lua_getfield(L, opts_idx, "http_version");
    if (lua_isnumber(L, -1)) {
        int hv = (int)lua_tointeger(L, -1);
        if (hv == 1) {
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
        } else if (hv == 2) {
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2_0);
        }
    }
    lua_pop(L, 1);

    /* headers table */
    lua_getfield(L, opts_idx, "headers");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
                const char *hkey = lua_tostring(L, -2);
                const char *hval = lua_tostring(L, -1);
                size_t hlen = strlen(hkey) + 2 + strlen(hval) + 1;
                char *hdr = (char *)malloc(hlen);
                if (hdr) {
                    snprintf(hdr, hlen, "%s: %s", hkey, hval);
                    headers = curl_slist_append(headers, hdr);
                    free(hdr);
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    if (headers)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    /* cookies */
    lua_getfield(L, opts_idx, "cookies");
    if (lua_isstring(L, -1)) {
        const char *cpath = lua_tostring(L, -1);
        /* Preserve the legacy combination of explicitly configured jars. */
        curl_apply_cookie_source(curl, source && source->format == COOKIE_JAR ? source : NULL);
        if (*cpath) {
            curl_easy_setopt(curl, CURLOPT_COOKIEFILE, cpath);
            curl_easy_setopt(curl, CURLOPT_COOKIEJAR, cpath);
        }
    } else {
        curl_apply_cookie_source(curl, source);
    }
    lua_pop(L, 1);

    return headers;
}

/*
 * Parse the raw header buffer into a Lua table on top of the stack.
 * Each header line "Key: Value\r\n" becomes headers["Key"] = "Value".
 */
static void push_headers_table(lua_State *L, const char *raw) {
    lua_newtable(L);
    const char *p = raw;
    while (p && *p) {
        const char *eol = strpbrk(p, "\r\n");
        if (!eol) eol = p + strlen(p);
        /* Skip status line */
        if (strncmp(p, "HTTP/", 5) != 0) {
            const char *colon = memchr(p, ':', (size_t)(eol - p));
            if (colon) {
                /* Key */
                size_t klen = (size_t)(colon - p);
                lua_pushlstring(L, p, klen);
                /* Value: skip leading space */
                const char *val = colon + 1;
                while (*val == ' ') val++;
                size_t vlen = (size_t)(eol - val);
                lua_pushlstring(L, val, vlen);
                lua_settable(L, -3);
            }
        }
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
        if (*p == '\0') break;
    }
}

/* ------------------------------------------------------------------ */
/* SHA-256 (standalone, no external dependency)                        */
/* ------------------------------------------------------------------ */

#include <stdint.h>

static const uint32_t sha256_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,
    0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,
    0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,
    0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,
    0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,
    0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,
    0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,
    0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
    0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
};

#define SHA256_ROTR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))
#define SHA256_CH(x,y,z) (((x) & (y)) ^ (~(x) & (z)))
#define SHA256_MAJ(x,y,z)(((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define SHA256_S0(x) (SHA256_ROTR(x,2)  ^ SHA256_ROTR(x,13) ^ SHA256_ROTR(x,22))
#define SHA256_S1(x) (SHA256_ROTR(x,6)  ^ SHA256_ROTR(x,11) ^ SHA256_ROTR(x,25))
#define SHA256_s0(x) (SHA256_ROTR(x,7)  ^ SHA256_ROTR(x,18) ^ ((x) >> 3))
#define SHA256_s1(x) (SHA256_ROTR(x,17) ^ SHA256_ROTR(x,19) ^ ((x) >> 10))

typedef struct {
    uint32_t state[8];
    uint64_t count;
    uint8_t  buf[64];
    size_t   buf_len;
} Sha256Ctx;

static void sha256_init(Sha256Ctx *ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->count = 0; ctx->buf_len = 0;
}

static void sha256_transform(uint32_t *state, const uint8_t *block) {
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)block[i*4]<<24)|((uint32_t)block[i*4+1]<<16)|
               ((uint32_t)block[i*4+2]<<8)|(uint32_t)block[i*4+3];
    for (i = 16; i < 64; i++)
        w[i] = SHA256_s1(w[i-2]) + w[i-7] + SHA256_s0(w[i-15]) + w[i-16];
    a=state[0]; b=state[1]; c=state[2]; d=state[3];
    e=state[4]; f=state[5]; g=state[6]; h=state[7];
    for (i = 0; i < 64; i++) {
        t1 = h + SHA256_S1(e) + SHA256_CH(e,f,g) + sha256_k[i] + w[i];
        t2 = SHA256_S0(a) + SHA256_MAJ(a,b,c);
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    state[0]+=a; state[1]+=b; state[2]+=c; state[3]+=d;
    state[4]+=e; state[5]+=f; state[6]+=g; state[7]+=h;
}

static void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len) {
    while (len > 0) {
        size_t room = 64 - ctx->buf_len;
        size_t take = len < room ? len : room;
        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take; ctx->count += take;
        data += take; len -= take;
        if (ctx->buf_len == 64) { sha256_transform(ctx->state, ctx->buf); ctx->buf_len = 0; }
    }
}

static void sha256_final(Sha256Ctx *ctx, uint8_t *digest) {
    uint64_t bit_count = ctx->count * 8;
    uint8_t pad = 0x80;
    sha256_update(ctx, &pad, 1);
    while (ctx->buf_len != 56) { uint8_t z = 0; sha256_update(ctx, &z, 1); }
    for (int i = 7; i >= 0; i--) { uint8_t bv = (uint8_t)(bit_count >> (i * 8)); sha256_update(ctx, &bv, 1); }
    for (int i = 0; i < 8; i++) {
        digest[i*4+0]=(ctx->state[i]>>24)&0xFF; digest[i*4+1]=(ctx->state[i]>>16)&0xFF;
        digest[i*4+2]=(ctx->state[i]>>8)&0xFF;  digest[i*4+3]=ctx->state[i]&0xFF;
    }
}

/* http.sha256(str) → 32-byte raw binary digest */
static int http_sha256(lua_State *L) {
    size_t in_len;
    const unsigned char *in = (const unsigned char *)luaL_checklstring(L, 1, &in_len);
    Sha256Ctx ctx;
    uint8_t digest[32];
    sha256_init(&ctx);
    sha256_update(&ctx, in, in_len);
    sha256_final(&ctx, digest);
    lua_pushlstring(L, (const char *)digest, 32);
    return 1;
}

/*
 * Shared implementation for GET / HEAD / POST.
 * method: 0 = GET, 1 = HEAD, 2 = POST
 * Stack on entry:
 *   1  url    (string)
 *   2  [post_body] (string, POST only)
 *   2/3 [options] (table, optional)
 * Returns: body (or "") , status_code , headers_table
 */
static int http_base64_encode(lua_State *L) {
    size_t in_len;
    const unsigned char *in = (const unsigned char *)luaL_checklstring(L, 1, &in_len);
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    size_t i = 0;
    while (i + 2 < in_len) {
        unsigned v = (in[i] << 16) | (in[i+1] << 8) | in[i+2];
        luaL_addchar(&b, tbl[(v >> 18) & 0x3F]);
        luaL_addchar(&b, tbl[(v >> 12) & 0x3F]);
        luaL_addchar(&b, tbl[(v >> 6) & 0x3F]);
        luaL_addchar(&b, tbl[v & 0x3F]);
        i += 3;
    }
    if (i < in_len) {
        unsigned v = in[i] << 16;
        luaL_addchar(&b, tbl[(v >> 18) & 0x3F]);
        if (i + 1 < in_len) {
            v |= in[i+1] << 8;
            luaL_addchar(&b, tbl[(v >> 12) & 0x3F]);
            luaL_addchar(&b, tbl[(v >> 6) & 0x3F]);
            luaL_addchar(&b, '=');
        } else {
            luaL_addchar(&b, tbl[(v >> 12) & 0x3F]);
            luaL_addchar(&b, '=');
            luaL_addchar(&b, '=');
        }
    }
    luaL_pushresult(&b);
    return 1;
}

static int http_base64_decode(lua_State *L) {
    size_t in_len;
    const char *in = luaL_checklstring(L, 1, &in_len);
    unsigned char dtable[256] = {0};
    for (int i = 0; i < 64; i++) dtable[(unsigned char)"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[i]] = i + 1;
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    size_t i = 0;
    unsigned v = 0, valb = 0;
    while (i < in_len) {
        unsigned char c = (unsigned char)in[i++];
        if (c == '=') break;
        if (!dtable[c]) continue;
        v = (v << 6) | (dtable[c] - 1);
        valb += 6;
        if (valb >= 8) {
            valb -= 8;
            luaL_addchar(&b, (char)((v >> valb) & 0xFF));
        }
    }
    luaL_pushresult(&b);
    return 1;
}

static int http_request(lua_State *L, int method) {
    const char *url = luaL_checkstring(L, 1);

    /* POST body at arg 2, options at 2 or 3 */
    const char *post_body = NULL;
    int opts_idx = 0;
    if (method == 2) {
        post_body = luaL_optstring(L, 2, "");
        if (lua_istable(L, 3)) opts_idx = 3;
    } else {
        if (lua_istable(L, 2)) opts_idx = 2;
    }

    HttpSession *session = get_session(L);

    CURL *curl = curl_easy_init();
    if (!curl) return luaL_error(L, "curl_easy_init failed");
    curl_easy_setopt(curl, CURLOPT_SHARE, download_manager_get_share());

    const char *outfile = NULL;
    if (opts_idx) {
        lua_getfield(L, opts_idx, "file");
        if (lua_isstring(L, -1))
            outfile = lua_tostring(L, -1);
        lua_pop(L, 1);
    }

    StrBuf body_buf    = {0};
    StrBuf headers_buf = {0};

    FILE *file_fp = NULL;
    if (outfile) {
#ifdef _WIN32
        wchar_t *wpath = utf8_to_wide_dup(outfile);
        if (wpath) {
            file_fp = _wfopen(wpath, L"wb");
            free(wpath);
        }
#else
        file_fp = fopen(outfile, "wb");
#endif
        if (!file_fp) {
            curl_easy_cleanup(curl);
            return luaL_error(L, "cannot open file for writing: %s", outfile);
        }
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,  curl_write_file);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA,      file_fp);
    } else {
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,  curl_write_body);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA,      &body_buf);
    }
    curl_easy_setopt(curl, CURLOPT_URL,            url);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_write_headers);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA,     &headers_buf);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS,      10L);
    curl_setup_accept_encoding(curl);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     "Mozilla/5.0 LUDO/1.0");
#ifdef DEBUG
    curl_setup_debug(curl, "http");
    dm_log("[http_request] %s", url);
#endif

    if (method == 1) {
        curl_easy_setopt(curl, CURLOPT_NOBODY,   1L);
    } else if (method == 2) {
        curl_easy_setopt(curl, CURLOPT_POST,     1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(post_body));
    }

    struct curl_slist *custom_hdrs = apply_options(L, curl, opts_idx,
                                                   http_module_get_cookie_source(L));

    CURLcode res = curl_easy_perform(curl);

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    /* Store last effective URL */
    if (session) {
        char *eff_url = NULL;
        curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff_url);
        if (eff_url)
            strncpy(session->last_url, eff_url,
                    sizeof(session->last_url) - 1);
    }

    curl_slist_free_all(custom_hdrs);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        int overflowed = body_buf.overflow;
        if (file_fp) fclose(file_fp);
        strbuf_free(&body_buf);
        strbuf_free(&headers_buf);
        if (overflowed) {
            return luaL_error(L, "http request failed: response body exceeds "
                                 "the %d MB in-memory limit",
                              (int)(HTTP_MAX_BODY / (1024 * 1024)));
        }
        return luaL_error(L, "http request failed: %s",
                          curl_easy_strerror(res));
    }

    /* Return: body (nil if file), status, headers */
    if (file_fp) {
        fclose(file_fp);
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, body_buf.data ? body_buf.data : "",
                        body_buf.data ? body_buf.len : 0);
    }
    lua_pushinteger(L, (lua_Integer)status);
    push_headers_table(L, headers_buf.data ? headers_buf.data : "");

    strbuf_free(&body_buf);
    strbuf_free(&headers_buf);
    return 3;
}

/* ------------------------------------------------------------------ */
/* Lua-callable functions                                               */
/* ------------------------------------------------------------------ */

static int lua_http_get(lua_State *L)  { return http_request(L, 0); }
static int lua_http_head(lua_State *L) { return http_request(L, 1); }
static int lua_http_post(lua_State *L) { return http_request(L, 2); }

static int lua_http_set_cookie(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    HttpCookieContext *cookies = get_cookie_context(L);
    if (cookies) {
        snprintf(cookies->source.path, sizeof(cookies->source.path), "%s", path);
        cookies->source.format = COOKIE_JAR;
        cookies->explicit_choice = true;
    }
    return 0;
}

static int lua_http_clear_cookies(lua_State *L) {
    HttpCookieContext *cookies = get_cookie_context(L);
    if (cookies) {
        cookies->source = (CookieSource){0};
        cookies->explicit_choice = true;
    }
    HttpSession *s = get_session(L);
    if (s) s->last_url[0] = '\0';
    return 0;
}

static int lua_http_get_last_url(lua_State *L) {
    HttpSession *s = get_session(L);
    lua_pushstring(L, (s && s->last_url[0]) ? s->last_url : "");
    return 1;
}

/* http.url_encode(str) */
static int lua_http_url_encode(lua_State *L) {
    size_t len;
    const char *s = luaL_checklstring(L, 1, &len);
    CURL *curl = curl_easy_init();
    if (!curl) return luaL_error(L, "curl_easy_init failed");
    curl_easy_setopt(curl, CURLOPT_SHARE, download_manager_get_share());
    char *enc = curl_easy_escape(curl, s, (int)len);
    if (enc) {
        lua_pushstring(L, enc);
        curl_free(enc);
    } else {
        lua_pushstring(L, s);
    }
    curl_easy_cleanup(curl);
    return 1;
}

/* http.url_decode(str) */
static int lua_http_url_decode(lua_State *L) {
    size_t len;
    const char *s = luaL_checklstring(L, 1, &len);
    CURL *curl = curl_easy_init();
    if (!curl) return luaL_error(L, "curl_easy_init failed");
    curl_easy_setopt(curl, CURLOPT_SHARE, download_manager_get_share());
    int out_len = 0;
    char *dec = curl_easy_unescape(curl, s, (int)len, &out_len);
    if (dec) {
        lua_pushlstring(L, dec, (size_t)out_len);
        curl_free(dec);
    } else {
        lua_pushstring(L, s);
    }
    curl_easy_cleanup(curl);
    return 1;
}

/* http.parse_url(url) -> {scheme, host, path, query, port} */
static int lua_http_parse_url(lua_State *L) {
    const char *url = luaL_checkstring(L, 1);

    /* Manual parse: scheme://[userinfo@]host[:port][/path][?query][#fragment] */
    lua_newtable(L);

    /* scheme */
    const char *cs = strstr(url, "://");
    if (cs) {
        lua_pushlstring(L, url, (size_t)(cs - url));
        lua_setfield(L, -2, "scheme");
        url = cs + 3;
    } else {
        lua_pushstring(L, "");
        lua_setfield(L, -2, "scheme");
    }

    /* skip userinfo (user:pass@) */
    const char *at = strchr(url, '@');
    if (at && at < strpbrk(url, "/?#"))   /* @ before path/query/fragment */
        url = at + 1;

    /* locate delimiters for the host[:port] part */
    const char *slash = strchr(url, '/');
    const char *q     = strchr(url, '?');
    const char *hash  = strchr(url, '#');
    const char *host_end = url + strlen(url);
    if (slash && slash < host_end) host_end = slash;
    if (q && q < host_end) host_end = q;
    if (hash && hash < host_end) host_end = hash;

    /* host[:port] */
    const char *colon = memchr(url, ':', (size_t)(host_end - url));
    if (colon) {
        lua_pushlstring(L, url, (size_t)(colon - url));
        lua_setfield(L, -2, "host");
        lua_pushlstring(L, colon + 1, (size_t)(host_end - colon - 1));
        lua_setfield(L, -2, "port");
    } else {
        lua_pushlstring(L, url, (size_t)(host_end - url));
        lua_setfield(L, -2, "host");
        lua_pushstring(L, "");
        lua_setfield(L, -2, "port");
    }

    /* path */
    if (slash) {
        const char *path_end = slash + strlen(slash);
        if (q && q < path_end) path_end = q;
        if (hash && hash < path_end) path_end = hash;
        lua_pushlstring(L, slash, (size_t)(path_end - slash));
        lua_setfield(L, -2, "path");
    } else {
        lua_pushstring(L, "/");
        lua_setfield(L, -2, "path");
    }

    /* query (strip fragment) */
    if (q) {
        const char *qend = q + 1 + strlen(q + 1);
        if (hash && hash > q) qend = hash;
        lua_pushlstring(L, q + 1, (size_t)(qend - q - 1));
        lua_setfield(L, -2, "query");
    } else {
        lua_pushstring(L, "");
        lua_setfield(L, -2, "query");
    }

    return 1;
}

/* http.read_cookie(filepath, name) -> value or nil
 *
 * Read a Netscape-format cookie file and return the value of a named
 * cookie.  Returns nil if the file cannot be opened or the cookie is
 * not found.  This is a pure file-parsing helper — it works on both
 * the session cookie file (set via http.set_cookie) and user-exported
 * cookie files.
 *
 * Netscape format (one cookie per line, TAB-separated):
 *   domain \t flag \t path \t secure \t expiry \t name \t value
 * Lines starting with '#' are comments and are skipped.
 */
static int lua_http_read_cookie(lua_State *L) {
    const char *filepath = luaL_checkstring(L, 1);
    const char *name     = luaL_checkstring(L, 2);

    FILE *f = NULL;
#ifdef _WIN32
    wchar_t *wpath = utf8_to_wide_dup(filepath);
    if (wpath) {
        f = _wfopen(wpath, L"r");
        free(wpath);
    }
#else
    f = fopen(filepath, "r");
#endif
    if (!f) {
        lua_pushnil(L);
        return 1;
    }

    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        /* Skip comment lines and empty lines.
         * Exception: libcurl encodes HttpOnly cookies as lines starting with
         * "#HttpOnly_" followed by the domain — strip that prefix and parse. */
        if (line[0] == '#') {
            if (strncmp(line, "#HttpOnly_", 10) == 0)
                memmove(line, line + 10, strlen(line + 10) + 1);
            else
                continue;
        }
        if (line[0] == '\n' || line[0] == '\r') continue;

        /* Parse: domain \t flag \t path \t secure \t expiry \t name \t value */
        char *fields[7];
        int n = 0;
        char *tok = line;
        while (n < 7) {
            fields[n] = tok;
            char *tab = strchr(tok, '\t');
            if (tab) {
                *tab = '\0';
                tok = tab + 1;
                n++;
            } else {
                n++;
                break;
            }
        }
        if (n < 7) continue;

        /* Strip trailing \r\n from the value field */
        size_t vlen = strlen(fields[6]);
        while (vlen > 0 && (fields[6][vlen-1] == '\r' || fields[6][vlen-1] == '\n'))
            fields[6][--vlen] = '\0';

        if (strcmp(fields[5], name) == 0) {
            lua_pushlstring(L, fields[6], vlen);
            fclose(f);
            return 1;
        }
    }

    fclose(f);
    lua_pushnil(L);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Async HTTP (GUI-only, worker thread + uiQueueMain)                   */
/* ------------------------------------------------------------------ */

#ifndef BUILD_CONSOLE

#define ASYNC_HTTP_QUEUE_CAP 64

typedef struct {
    char   url[4096];
    char   user_agent[256];
    HttpCookieContext cookies;
    long   timeout;
    int    callback_ref;
    lua_State *main_L;
    unsigned main_generation;   /* state lifetime token, see track_ensure */
    int    header_count;
    char   header_keys[16][256];
    char  *header_vals[16];
    int    method;              /* 0 = GET, 2 = POST */
    char  *post_data;           /* heap copy of POST body (worker frees) */
    size_t post_data_len;
} AsyncHttpTask;

typedef struct {
    char       *body;
    size_t      body_len;
    long        status;
    char       *header_data;
    char        error[256];   /* non-empty when the transfer failed */
    int         callback_ref;
    lua_State   *main_L;
    unsigned    main_generation;
    HttpCookieContext cookies;
} AsyncHttpResult;

#define MAX_TRACKED_STATES 16
static struct {
    lua_State *L;
    unsigned   generation;  /* bumped on every cancel; stale results are dropped */
    int pending;
    int cancelled;
} g_async_track[MAX_TRACKED_STATES];

static int track_find(lua_State *L) {
    int i;
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == L) return i;
    }
    return -1;
}

/* Register a state that is about to queue work and return its generation.
   Task and result records carry this token so a callback created before a
   cancel can never be delivered to a state object that has since been closed
   (a closed state may be replaced by a new lua_State at the same address).
   Generations come from a monotonically increasing counter, so a freed slot
   never hands its old value to a different state lifetime.  Returns 0 when no
   slot is free; callers must treat that as a failure (fail closed). */
static unsigned g_generation_counter;

static unsigned track_ensure(lua_State *L) {
    int i;
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == L) return g_async_track[i].generation;
    }
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == NULL) {
            g_async_track[i].L = L;
            g_async_track[i].generation = ++g_generation_counter;
            g_async_track[i].pending = 0;
            g_async_track[i].cancelled = 0;
            return g_async_track[i].generation;
        }
    }
    return 0;
}

static void track_inc(lua_State *L) {
    int i;
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == L) { g_async_track[i].pending++; g_async_track[i].cancelled = 0; return; }
    }
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == NULL) {
            g_async_track[i].L = L;
            if (g_async_track[i].generation == 0) g_async_track[i].generation = 1;
            g_async_track[i].pending = 1;
            g_async_track[i].cancelled = 0;
            return;
        }
    }
}

static void track_dec(lua_State *L) {
    int i;
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == L) {
            if (g_async_track[i].pending > 0) g_async_track[i].pending--;
            return;
        }
    }
}

static int track_get(lua_State *L) {
    int i;
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == L) return g_async_track[i].pending;
    }
    return 0;
}

static void track_remove(lua_State *L) {
    int i;
    for (i = 0; i < MAX_TRACKED_STATES; i++) {
        if (g_async_track[i].L == L) {
            g_async_track[i].L = NULL;
            g_async_track[i].pending = 0;
            g_async_track[i].cancelled = 0;
            return;
        }
    }
}

static struct {
    AsyncHttpTask  *ring;
    int             cap;
    int             head;
    int             tail;
    int             count;
    int             shutdown;
    ludo_mutex_t    mutex;
    ludo_cond_t     not_empty;
    ludo_cond_t     not_full;
    ludo_thread_t   thread;
    int             running;
} g_async;

static int async_http_queue_push(AsyncHttpTask *task) {
    int accepted = 0;
    ludo_mutex_lock(&g_async.mutex);
    while (g_async.count == g_async.cap && !g_async.shutdown) {
        ludo_cond_wait(&g_async.not_full, &g_async.mutex);
        ludo_cond_reset(&g_async.not_full);
    }
    if (!g_async.shutdown) {
        g_async.ring[g_async.tail] = *task;
        g_async.tail = (g_async.tail + 1) % g_async.cap;
        g_async.count++;
        track_inc(task->main_L);
        ludo_cond_broadcast(&g_async.not_empty);
        accepted = 1;
    }
    ludo_mutex_unlock(&g_async.mutex);
    return accepted;
}

static int async_http_queue_pop(AsyncHttpTask *out) {
    ludo_mutex_lock(&g_async.mutex);
    while (g_async.count == 0 && !g_async.shutdown) {
        ludo_cond_reset(&g_async.not_empty);
        ludo_cond_wait(&g_async.not_empty, &g_async.mutex);
    }
    if (g_async.shutdown && g_async.count == 0) {
        ludo_mutex_unlock(&g_async.mutex);
        return 0;
    }
    *out = g_async.ring[g_async.head];
    g_async.head = (g_async.head + 1) % g_async.cap;
    g_async.count--;
    ludo_cond_broadcast(&g_async.not_full);
    ludo_mutex_unlock(&g_async.mutex);
    return 1;
}

static void async_http_task_clear(AsyncHttpTask *task) {
    for (int i = 0; i < task->header_count; i++) {
        free(task->header_vals[i]);
        task->header_vals[i] = NULL;
    }
    task->header_count = 0;
    free(task->post_data);
    task->post_data = NULL;
    task->post_data_len = 0;
}

void async_http_cancel_all_for_L(lua_State *L) {
    if (!g_async.running) return;
    ludo_mutex_lock(&g_async.mutex);
    int idx = g_async.head;
    int i;
    for (i = 0; i < g_async.count; i++) {
        if (g_async.ring[idx].main_L == L) {
            luaL_unref(L, LUA_REGISTRYINDEX, g_async.ring[idx].callback_ref);
            g_async.ring[idx].main_L = NULL;
            g_async.ring[idx].callback_ref = LUA_NOREF;
            async_http_task_clear(&g_async.ring[idx]);
            track_dec(L);
        }
        idx = (idx + 1) % g_async.cap;
    }
    ludo_mutex_unlock(&g_async.mutex);

    /* Mark this Lua state as cancelled so that any in-flight async results
       delivered after we return will be silently discarded instead of trying
       to call into a possibly-closed Lua state. */
    int trk = track_find(L);
    if (trk >= 0) g_async_track[trk].cancelled = 1;

    /* Bump the generation so callbacks captured under the old one are
       discarded, not delivered into a Lua state that is about to close. */
    if (trk >= 0) {
        g_async_track[trk].generation = ++g_generation_counter;
        g_async_track[trk].cancelled = 1;
    }

    for (i = 0; i < 600; i++) {   /* 600 x 10ms = 6 seconds */
        if (track_get(L) == 0) break;
        uiMainStep(0);
        Sleep(10);
    }

    track_remove(L);
}

static void async_http_on_main(void *data) {
    AsyncHttpResult *r = (AsyncHttpResult *)data;
    lua_State *L = r->main_L;
    int trk = track_find(L);

    /* Discard results whose state has been cancelled or has since been
       recycled.  A recycled state can reuse the same lua_State address, so
       the address alone does not prove the state is still ours; the
       generation token does.  When tracking has been cleared the state may
       already be freed, so it must not be dereferenced. */
    if (trk < 0 || r->main_generation != g_async_track[trk].generation) {
        gui_log(LOG_WARNING,
                "[async_http] result discarded: Lua state already closed");
        free(r->body);
        free(r->header_data);
        free(r);
        return;
    }
    if (g_async_track[trk].cancelled) {
        /* Cancelled but still tracked (drain loop is running). L is valid. */
        luaL_unref(L, LUA_REGISTRYINDEX, r->callback_ref);
        track_dec(L);
        free(r->body);
        free(r->header_data);
        free(r);
        return;
    }

    lua_rawgeti(L, LUA_REGISTRYINDEX, r->callback_ref);
    luaL_unref(L, LUA_REGISTRYINDEX, r->callback_ref);

    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        track_dec(L);
        free(r->body);
        free(r->header_data);
        free(r);
        return;
    }

    lua_pushlstring(L, r->body ? r->body : "", r->body_len);
    lua_pushinteger(L, r->status);
    push_headers_table(L, r->header_data ? r->header_data : "");

    /* The callback contract stays (body, status, headers); a failed transfer
       arrives with status 0.  Record why, including the body size limit, so a
       truncated response is never mistaken for a complete one. */
    if (r->error[0] != '\0') {
        gui_log(LOG_ERROR, "[async_http] request failed: %s", r->error);
    }

    bool scoped = r->cookies.scoped;
    HttpCookieScope cookie_scope = {.context = r->cookies};
    if (scoped) http_module_push_cookie_scope(L, &cookie_scope);
    int callback_status = lua_pcall(L, 3, 0, 0);
    if (scoped) http_module_pop_cookie_scope(&cookie_scope);
    if (callback_status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        if (err) gui_log(LOG_ERROR, "[async_http] callback error: %s", err);
        lua_pop(L, 1);
    }

    track_dec(L);
    free(r->body);
    free(r->header_data);
    free(r);
}

static void *async_http_worker(void *arg) {
    (void)arg;
    AsyncHttpTask task;
    while (async_http_queue_pop(&task)) {
        if (task.main_L == NULL) {
            async_http_task_clear(&task);
            continue;
        }
        CURL *curl = curl_easy_init();
        if (!curl) { async_http_task_clear(&task); continue; }
        curl_easy_setopt(curl, CURLOPT_SHARE, download_manager_get_share());

        StrBuf body_buf    = {0};
        StrBuf headers_buf = {0};

        curl_easy_setopt(curl, CURLOPT_URL,            task.url);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,  curl_write_body);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA,      &body_buf);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_write_headers);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA,     &headers_buf);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS,      10L);
        curl_setup_accept_encoding(curl);
        curl_easy_setopt(curl, CURLOPT_USERAGENT,
                         task.user_agent[0] ? task.user_agent
                                            : "Mozilla/5.0 LUDO/1.0");

        if (task.method == 2 && task.post_data) {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, task.post_data);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)task.post_data_len);
        }

        if (task.timeout > 0)
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, task.timeout);

        struct curl_slist *headers = NULL;
        for (int i = 0; i < task.header_count; i++) {
            const char *hkey = task.header_keys[i];
            const char *hval = task.header_vals[i] ? task.header_vals[i] : "";
            size_t hlen = strlen(hkey) + 2 + strlen(hval) + 1;
            char *hdr = (char *)malloc(hlen);
            if (hdr) {
                snprintf(hdr, hlen, "%s: %s", hkey, hval);
                headers = curl_slist_append(headers, hdr);
                free(hdr);
            }
        }
        if (headers)
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

#ifdef DEBUG
        curl_setup_debug(curl, "async_http");
        dm_log("[async_http] %s", task.url);
#endif
        curl_apply_cookie_source(curl, &task.cookies.source);

        CURLcode res = curl_easy_perform(curl);

        long http_status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);

        AsyncHttpResult *result = (AsyncHttpResult *)malloc(sizeof(AsyncHttpResult));
        if (result) {
            memset(result, 0, sizeof(*result));
            result->body_len    = body_buf.len;
            result->body        = body_buf.data;
            result->status      = (res == CURLE_OK) ? http_status : 0;
            result->header_data = headers_buf.data;
            if (res != CURLE_OK)
                http_body_error_text(&body_buf, res,
                                     result->error, sizeof(result->error));
            result->callback_ref = task.callback_ref;
            result->main_L      = task.main_L;
            result->main_generation = task.main_generation;
            result->cookies = task.cookies;
            uiQueueMain(async_http_on_main, result);
        } else {
            strbuf_free(&body_buf);
            strbuf_free(&headers_buf);
        }

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        async_http_task_clear(&task);
    }
    return NULL;
}

void async_http_init(void) {
    if (g_async.running) return;   /* already initialized (idempotent) */
    memset(&g_async, 0, sizeof(g_async));
    memset(g_async_track, 0, sizeof(g_async_track));
    g_async.cap = ASYNC_HTTP_QUEUE_CAP;
    g_async.ring = (AsyncHttpTask *)malloc(
        (size_t)g_async.cap * sizeof(AsyncHttpTask));
    if (!g_async.ring) return;
    ludo_mutex_init(&g_async.mutex);
    ludo_cond_init(&g_async.not_empty);
    ludo_cond_init(&g_async.not_full);
    if (ludo_thread_create(&g_async.thread, async_http_worker, NULL) == 0)
        g_async.running = 1;
}

void async_http_shutdown(void) {
    if (!g_async.running) return;
    ludo_mutex_lock(&g_async.mutex);
    g_async.shutdown = 1;
    ludo_cond_broadcast(&g_async.not_empty);
    ludo_cond_broadcast(&g_async.not_full);
    ludo_mutex_unlock(&g_async.mutex);
    ludo_thread_join(g_async.thread);
    g_async.running = 0;

    ludo_cond_destroy(&g_async.not_empty);
    ludo_cond_destroy(&g_async.not_full);
    ludo_mutex_destroy(&g_async.mutex);
    free(g_async.ring);
    memset(&g_async, 0, sizeof(g_async));
}

static void async_http_ensure_init(void) {
    if (!g_async.running) async_http_init();
}

static int lua_http_get_async(lua_State *L) {
    const char *url = luaL_checkstring(L, 1);
    int opts_idx = lua_istable(L, 2) ? 2 : 0;
    luaL_checktype(L, 3, LUA_TFUNCTION);
    async_http_ensure_init();

    lua_pushvalue(L, 3);
    int cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);

    AsyncHttpTask task;
    memset(&task, 0, sizeof(task));
    strncpy(task.url, url, sizeof(task.url) - 1);
    task.callback_ref = cb_ref;
    task.main_L = L;
    task.main_generation = track_ensure(L);
    if (task.main_generation == 0) {
        /* No tracking slot: fail closed rather than queue a callback that can
           never be validated against the state's lifetime. */
        luaL_unref(L, LUA_REGISTRYINDEX, cb_ref);
        return luaL_error(L, "http.get_async: too many Lua states with pending "
                             "async requests");
    }
    task.timeout = 30;

    if (opts_idx) {
        lua_getfield(L, opts_idx, "user_agent");
        if (lua_isstring(L, -1))
            strncpy(task.user_agent, lua_tostring(L, -1), sizeof(task.user_agent) - 1);
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "timeout");
        if (lua_isnumber(L, -1))
            task.timeout = lua_tointeger(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "headers");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) && task.header_count < 16) {
                const char *k = lua_tostring(L, -2);
                const char *v = lua_tostring(L, -1);
                if (k && v) {
                    char *dup = (char *)malloc(strlen(v) + 1);
                    if (dup) {
                        strncpy(task.header_keys[task.header_count], k, 255);
                        task.header_keys[task.header_count][255] = '\0';
                        strcpy(dup, v);
                        task.header_vals[task.header_count] = dup;
                        task.header_count++;
                    }
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    HttpCookieContext *cookies = get_cookie_context(L);
    if (cookies) task.cookies = *cookies;

    if (!async_http_queue_push(&task)) {
        async_http_task_clear(&task);
        luaL_unref(L, LUA_REGISTRYINDEX, cb_ref);
    }
    return 0;
}

/* http.post_async(url, body, [opts], callback) -> bool [, err]
 * Asynchronous POST for GUI builds. Runs on the async worker thread;
 * the callback is invoked on the main/UI thread as
 *   callback(body, status, headers)
 * just like http.get_async. */
static int lua_http_post_async(lua_State *L) {
    const char *url = luaL_checkstring(L, 1);
    size_t body_len = 0;
    const char *body = luaL_optlstring(L, 2, "", &body_len);
    int opts_idx = 0;
    int cb_idx;
    if (lua_istable(L, 3)) {
        opts_idx = 3;
        cb_idx = 4;
    } else {
        cb_idx = 3;
    }
    luaL_checktype(L, cb_idx, LUA_TFUNCTION);
    async_http_ensure_init();

    lua_pushvalue(L, cb_idx);
    int cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);

    AsyncHttpTask task;
    memset(&task, 0, sizeof(task));
    strncpy(task.url, url, sizeof(task.url) - 1);
    task.callback_ref = cb_ref;
    task.main_L = L;
    task.main_generation = track_ensure(L);
    if (task.main_generation == 0) {
        /* No tracking slot: fail closed rather than queue a callback that can
           never be validated against the state's lifetime. */
        luaL_unref(L, LUA_REGISTRYINDEX, cb_ref);
        return luaL_error(L, "http.post_async: too many Lua states with pending "
                             "async requests");
    }
    task.timeout = 30;
    task.method = 2;

    task.post_data = (char *)malloc(body_len + 1);
    if (task.post_data) {
        memcpy(task.post_data, body, body_len);
        task.post_data[body_len] = '\0';
        task.post_data_len = body_len;
    }

    if (opts_idx) {
        lua_getfield(L, opts_idx, "user_agent");
        if (lua_isstring(L, -1))
            strncpy(task.user_agent, lua_tostring(L, -1), sizeof(task.user_agent) - 1);
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "timeout");
        if (lua_isnumber(L, -1))
            task.timeout = lua_tointeger(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "headers");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) && task.header_count < 16) {
                const char *k = lua_tostring(L, -2);
                const char *v = lua_tostring(L, -1);
                if (k && v) {
                    char *dup = (char *)malloc(strlen(v) + 1);
                    if (dup) {
                        strncpy(task.header_keys[task.header_count], k, 255);
                        task.header_keys[task.header_count][255] = '\0';
                        strcpy(dup, v);
                        task.header_vals[task.header_count] = dup;
                        task.header_count++;
                    }
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    HttpCookieContext *cookies = get_cookie_context(L);
    if (cookies) task.cookies = *cookies;

    if (!async_http_queue_push(&task)) {
        async_http_task_clear(&task);
        luaL_unref(L, LUA_REGISTRYINDEX, cb_ref);
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "HTTP async queue is full or shutting down");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

#else /* BUILD_CONSOLE */

static int lua_http_get_async(lua_State *L) {
    (void)L;
    lua_pushnil(L);
    lua_pushstring(L, "http.get_async requires GUI build");
    return 2;
}

static int lua_http_post_async(lua_State *L) {
    (void)L;
    lua_pushnil(L);
    lua_pushstring(L, "http.post_async requires GUI build");
    return 2;
}

#endif /* BUILD_CONSOLE */

/* ------------------------------------------------------------------ */
/* C-level HTTP GET (no Lua dependency)                                  */
/* ------------------------------------------------------------------ */

void http_raw_result_free(HttpRawResult *r) {
    if (!r) return;
    free(r->body);
    free(r->resp_headers);
    memset(r, 0, sizeof(*r));
}

int http_raw_get(const char *url, const char *headers_str, HttpRawResult *result) {
    memset(result, 0, sizeof(*result));

    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(result->error, sizeof(result->error), "curl_easy_init failed");
        return -1;
    }
    curl_easy_setopt(curl, CURLOPT_SHARE, download_manager_get_share());

    StrBuf body_buf    = {0};
    StrBuf headers_buf = {0};

    curl_easy_setopt(curl, CURLOPT_URL,            url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,  curl_write_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA,      &body_buf);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_write_headers);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA,     &headers_buf);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS,      10L);
    curl_setup_accept_encoding(curl);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 LUDO/1.0");
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");
#ifdef DEBUG
    curl_setup_debug(curl, "http_raw");
    dm_log("[http_raw_get] %s", url);
#endif

    struct curl_slist *custom_hdrs = NULL;
    if (headers_str && headers_str[0]) {
        char *lines = strdup(headers_str);
        if (lines) {
            char *p = lines;
            while (p && *p) {
                char *end = strchr(p, '\n');
                if (end) *end = '\0';
                size_t plen = strlen(p);
                while (plen > 0 && (p[plen - 1] == '\r')) p[--plen] = '\0';

                char *colon = strchr(p, ':');
                if (colon) {
                    *colon = '\0';
                    const char *v = colon + 1;
                    while (*v == ' ' || *v == '\t') v++;
                    size_t hlen = strlen(p) + 2 + strlen(v) + 1;
                    char *hdr = (char *)malloc(hlen);
                    if (hdr) {
                        snprintf(hdr, hlen, "%s: %s", p, v);
                        custom_hdrs = curl_slist_append(custom_hdrs, hdr);
                        free(hdr);
                    }
                }
                p = end ? end + 1 : NULL;
            }
            free(lines);
        }
    }
    if (custom_hdrs)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, custom_hdrs);

    CURLcode res = curl_easy_perform(curl);

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    curl_slist_free_all(custom_hdrs);
    curl_easy_cleanup(curl);

    result->status_code = status;
    result->curl_ok = (res == CURLE_OK) ? 1 : 0;

    if (res != CURLE_OK) {
        http_body_error_text(&body_buf, res, result->error, sizeof(result->error));
        result->body = body_buf.data;
        result->body_len = body_buf.len;
        free(headers_buf.data);
        return -1;
    }

    result->body = body_buf.data;
    result->body_len = body_buf.len;

    if (headers_buf.data) {
        size_t hdr_cap = headers_buf.len * 2 + 1;
        char *parsed = (char *)malloc(hdr_cap);
        if (parsed) {
            size_t parsed_len = 0;
            const char *hp = headers_buf.data;
            while (hp && *hp) {
                const char *eol = strpbrk(hp, "\r\n");
                if (!eol) eol = hp + strlen(hp);
                if (strncmp(hp, "HTTP/", 5) != 0) {
                    const char *colon = memchr(hp, ':', (size_t)(eol - hp));
                    if (colon) {
                        size_t klen = (size_t)(colon - hp);
                        const char *val = colon + 1;
                        while (*val == ' ') val++;
                        size_t vlen = (size_t)(eol - val);
                        size_t needed = klen + 2 + vlen + 1;
                        if (parsed_len + needed < hdr_cap) {
                            memcpy(parsed + parsed_len, hp, klen);
                            parsed_len += klen;
                            parsed[parsed_len++] = ':';
                            parsed[parsed_len++] = ' ';
                            memcpy(parsed + parsed_len, val, vlen);
                            parsed_len += vlen;
                            parsed[parsed_len++] = '\n';
                        }
                    }
                }
                hp = eol;
                while (*hp == '\r' || *hp == '\n') hp++;
                if (*hp == '\0') break;
            }
            parsed[parsed_len] = '\0';
            result->resp_headers = parsed;
        }
        free(headers_buf.data);
    }

    return 0;
}

const CookieSource *http_module_get_cookie_source(lua_State *L) {
    HttpCookieContext *cookies = get_cookie_context(L);
    return cookies && cookies->source.path[0] ? &cookies->source : NULL;
}

void http_module_push_cookie_scope(lua_State *L, HttpCookieScope *scope) {
    scope->state = L;
    scope->previous = current_cookie_scope;
    scope->context.scoped = true;
    current_cookie_scope = scope;
}

void http_module_pop_cookie_scope(const HttpCookieScope *scope) {
    current_cookie_scope = scope->previous;
}

void http_module_load_plugin_cookies(lua_State *L, const char *plugin_path) {
    HttpCookieContext *cookies = get_cookie_context(L);
    if (cookies && !cookies->explicit_choice)
        cookie_source_discover(plugin_path, &cookies->source);
}

/* ------------------------------------------------------------------ */
/* Module registration                                                  */
/* ------------------------------------------------------------------ */

static const luaL_Reg http_funcs[] = {
    { "get",          lua_http_get         },
    { "get_async",    lua_http_get_async   },
    { "head",         lua_http_head        },
    { "post",         lua_http_post        },
    { "post_async",   lua_http_post_async  },
    { "set_cookie",   lua_http_set_cookie  },
    { "clear_cookies",lua_http_clear_cookies },
    { "get_last_url", lua_http_get_last_url },
    { "url_encode",   lua_http_url_encode  },
    { "url_decode",   lua_http_url_decode  },
    { "parse_url",    lua_http_parse_url   },
    { "base64_encode", http_base64_encode  },
    { "base64_decode", http_base64_decode  },
    { "sha256",        http_sha256         },
    { "read_cookie",  lua_http_read_cookie },
    { NULL,           NULL                 }
};

void http_module_register(lua_State *L) {
    /* Create and stash a per-state session object */
    HttpSession *session = (HttpSession *)lua_newuserdata(L, sizeof(HttpSession));
    memset(session, 0, sizeof(HttpSession));
    lua_pushlightuserdata(L, (void *)HTTP_SESSION_KEY);
    lua_pushvalue(L, -2);
    lua_settable(L, LUA_REGISTRYINDEX);
    lua_pop(L, 1);

    /* Register http.* table as a global */
    luaL_newlib(L, http_funcs);
    lua_setglobal(L, "http");
}
