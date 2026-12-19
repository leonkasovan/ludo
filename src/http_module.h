#ifndef LUDO_HTTP_MODULE_H
#define LUDO_HTTP_MODULE_H

#include <lua.h>
#include <curl/curl.h>
#include <stdbool.h>
#include "cookie_source.h"

/*
 * Registers the "http" library into the given Lua state.
 * After this call Lua scripts can call:
 *
 *   body, status, headers = http.get(url [, options])
 *   http.get_async(url, options, callback)   -- GUI only, callback on main thread
 *   status, headers        = http.head(url [, options])
 *   body, status, headers  = http.post(url, body [, options])
 *   http.set_cookie(filepath)
 *   http.clear_cookies()
 *   last_url               = http.get_last_url()
 *   encoded                = http.url_encode(str)
 *   decoded                = http.url_decode(str)
 *   tbl                    = http.parse_url(url)
 *
 *   Cookie state set via http.set_cookie() is automatically shared with
 *   ludo.newDownload() — downloads will use the same cookie jar.
 *
 * The options table may contain:
 *   user_agent       (string)
 *   follow_redirects (boolean, default true)
 *   timeout          (number, seconds)
 *   headers          (table of string->string)
 *   cookies          (string, path to cookiejar file)
 */
void http_module_register(lua_State *L);

#ifndef BUILD_CONSOLE
void async_http_init(void);
void async_http_shutdown(void);
void async_http_cancel_all_for_L(lua_State *L);
#endif

/* C-level HTTP GET result (no Lua dependency) */
typedef struct {
    char  *body;
    size_t body_len;
    long   status_code;
    char  *resp_headers;   /* "Key: Value\n" formatted, caller must free */
    char   error[256];     /* curl error message if curl_ok == 0 */
    int    curl_ok;        /* 1 if curl_easy_perform succeeded */
} HttpRawResult;

void  http_raw_result_free(HttpRawResult *r);
int   http_raw_get(const char *url, const char *headers_str, HttpRawResult *result);

/* Shared curl setup utilities */
void curl_setup_accept_encoding(CURL *curl);
void curl_setup_debug(CURL *curl, const char *tag);

typedef struct {
    CookieSource source;
    bool explicit_choice;
    bool scoped;
} HttpCookieContext;

typedef struct HttpCookieScope {
    HttpCookieContext context;
    lua_State *state;
    struct HttpCookieScope *previous;
} HttpCookieScope;

const CookieSource *http_module_get_cookie_source(lua_State *L);
void http_module_push_cookie_scope(lua_State *L, HttpCookieScope *scope);
void http_module_pop_cookie_scope(const HttpCookieScope *scope);
void http_module_load_plugin_cookies(lua_State *L, const char *plugin_path);

#endif /* LUDO_HTTP_MODULE_H */
