#ifndef LUDO_COOKIE_SOURCE_H
#define LUDO_COOKIE_SOURCE_H

#include <curl/curl.h>
#include <stdbool.h>

typedef enum {
    COOKIE_JAR = 0,       /* Existing writable Netscape jar */
    COOKIE_EXPORT_TXT,
    COOKIE_EXPORT_JSON
} CookieFormat;

typedef struct {
    char path[1024];
    CookieFormat format;
} CookieSource;

/* Select the first existing sidecar. A missing sidecar leaves source alone. */
void cookie_source_discover(const char *plugin_path, CookieSource *source);
void curl_apply_cookie_source(CURL *curl, const CookieSource *source);

struct cJSON;
bool cookie_source_browser_records(const char *url, const struct cJSON *cookies,
                                   struct curl_slist **records);

#endif
