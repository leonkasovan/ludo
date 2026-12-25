#include "cookie_source.h"
#include "dm_log.h"
#include "platform_utils.h"
#include "../third_party/cJSON/cJSON.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define COOKIE_EXPORT_LIMIT (4 * 1024 * 1024)

void cookie_source_discover(const char *plugin_path, CookieSource *source) {
    const char *extensions[] = {".txt", ".json"};
    const char *extension = strrchr(plugin_path, '.');
    if (!extension || (size_t)(extension - plugin_path) >= sizeof(source->path) - 5)
        return;

    for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
        char path[sizeof(source->path)];
        snprintf(path, sizeof(path), "%.*s%s", (int)(extension - plugin_path),
                 plugin_path, extensions[i]);
        FILE *file = fopen_utf8(path, "rb");
        if (file) {
            fclose(file);
            if (path_absolute(path, source->path, sizeof(source->path)))
                source->format = i == 0 ? COOKIE_EXPORT_TXT : COOKIE_EXPORT_JSON;
            else {
                source->path[0] = '\0';
                dm_log("[cookies] Cannot resolve cookie export path: %s", path);
            }
            return;
        }
        if (errno != ENOENT) {
            source->path[0] = '\0';
            dm_log("[cookies] Cannot open cookie export: %s", path);
            return;
        }
    }
}

static const char *json_string(const cJSON *object, const char *key) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static bool cookie_field(const char *value, const char *forbidden) {
    if (!value || strpbrk(value, forbidden)) return false;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return false;
    return true;
}

static const char *const public_suffix_rules[] = {
#include "public_suffix_rules.inc"
};

static int compare_suffix_rule(const void *key, const void *entry) {
    return strcmp(key, *(const char *const *)entry);
}

static bool has_suffix_rule(const char *rule) {
    return bsearch(rule, public_suffix_rules,
                   sizeof(public_suffix_rules) / sizeof(public_suffix_rules[0]),
                   sizeof(public_suffix_rules[0]), compare_suffix_rule) != NULL;
}

static bool is_public_suffix(const char *domain) {
    const char *dot = strchr(domain, '.');
    if (!dot) return true; /* Default PSL rule is "*". */
    char rule[256];
    snprintf(rule, sizeof(rule), "!%s", domain);
    if (has_suffix_rule(rule)) return false;
    snprintf(rule, sizeof(rule), "*%s", dot);
    return has_suffix_rule(domain) || has_suffix_rule(rule);
}

bool cookie_source_browser_records(const char *url, const cJSON *cookies,
                                   struct curl_slist **records) {
    *records = NULL;
    if (!cJSON_IsArray(cookies)) return false;

    CURLU *parsed = curl_url();
    if (!parsed) return false;
    char *host = NULL;
    char *scheme = NULL;
    bool ok = curl_url_set(parsed, CURLUPART_URL, url, 0) == CURLUE_OK &&
              curl_url_get(parsed, CURLUPART_HOST, &host, 0) == CURLUE_OK &&
              curl_url_get(parsed, CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK &&
              (!strcmp(scheme, "http") || !strcmp(scheme, "https"));
    if (ok) {
        for (char *p = host; *p; p++)
            if (*p >= 'A' && *p <= 'Z') *p += 'a' - 'A';
    }

    const cJSON *cookie;
    cJSON_ArrayForEach(cookie, cookies) {
        if (!ok) break;
        const char *domain = json_string(cookie, "domain");
        const char *path = json_string(cookie, "path");
        const char *name = json_string(cookie, "name");
        const char *value = json_string(cookie, "value");
        const cJSON *host_only = cJSON_GetObjectItemCaseSensitive(cookie, "hostOnly");
        const cJSON *secure = cJSON_GetObjectItemCaseSensitive(cookie, "secure");
        const cJSON *session = cJSON_GetObjectItemCaseSensitive(cookie, "session");
        const cJSON *expiration = cJSON_GetObjectItemCaseSensitive(cookie, "expirationDate");

        if (domain && domain[0] == '.') domain++;
        if (!domain || !*domain || strlen(domain) > 253 ||
            !cJSON_IsBool(host_only) || !cJSON_IsBool(secure) ||
            !cJSON_IsBool(session) || cJSON_GetObjectItemCaseSensitive(cookie, "partitionKey") ||
            !path || path[0] != '/' || !cookie_field(path, "") ||
            !cookie_field(name, " =;,") || !*name || !cookie_field(value, ";,") ||
            (!cJSON_IsTrue(session) && !cJSON_IsNumber(expiration)))
            continue;

        bool subdomains = cJSON_IsFalse(host_only);
        bool exact = strcmp(host, domain) == 0;
        size_t host_len = strlen(host), domain_len = strlen(domain);
        bool parent = host_len > domain_len && host[host_len - domain_len - 1] == '.' &&
                      strcmp(host + host_len - domain_len, domain) == 0;
        if ((!exact && !(subdomains && parent)) ||
            (subdomains &&
             (strspn(domain, ".-0123456789abcdefghijklmnopqrstuvwxyz") != domain_len ||
              domain[domain_len - 1] == '.' || is_public_suffix(domain))))
            continue;

        double expires = cJSON_IsTrue(session) ? 0 : expiration->valuedouble;
        if (!cJSON_IsTrue(session) && !(expires >= 1 && expires <= 253402300799.0))
            continue;
        if (domain[0] == '[' && domain[domain_len - 1] == ']') {
            domain++;
            domain_len -= 2;
        }
        char line[5000];
        int len = snprintf(line, sizeof(line), "%.*s\t%s\t%s\t%s\t%lld\t%s\t%s",
                           (int)domain_len, domain, subdomains ? "TRUE" : "FALSE", path,
                           cJSON_IsTrue(secure) ? "TRUE" : "FALSE", (long long)expires,
                           name, value);
        if (len <= 0 || (size_t)len >= sizeof(line)) continue;
        struct curl_slist *next = curl_slist_append(*records, line);
        if (!next) {
            ok = false;
            break;
        }
        *records = next;
    }
    curl_free(host);
    curl_free(scheme);
    curl_url_cleanup(parsed);
    if (!*records && cJSON_GetArraySize(cookies) != 0) ok = false;
    if (!ok) {
        curl_slist_free_all(*records);
        *records = NULL;
    }
    return ok;
}

static bool load_json_cookies(CURL *curl, char *buf, size_t len) {
    cJSON *root = cJSON_ParseWithLengthOpts(buf, len, NULL, true);
    const cJSON *cookies = cJSON_IsArray(root) ? root :
                          cJSON_GetObjectItemCaseSensitive(root, "cookies");
    if (!cJSON_IsArray(cookies)) {
        cJSON_Delete(root);
        return false;
    }

    size_t valid = 0;
    const cJSON *cookie;
    cJSON_ArrayForEach(cookie, cookies) {
        const char *domain = json_string(cookie, "domain");
        const char *path = json_string(cookie, "path");
        const char *name = json_string(cookie, "name");
        const char *value = json_string(cookie, "value");
        const cJSON *partition = cJSON_GetObjectItemCaseSensitive(cookie, "partitionKey");
        if (!path) path = "/";
        if (!domain || !*domain || strspn(domain, ".-0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != strlen(domain) ||
            path[0] != '/' || !cookie_field(path, "") ||
            !cookie_field(name, " =;,") || !*name || !cookie_field(value, ";,") ||
            (partition && !cJSON_IsNull(partition)))
            continue;
        const cJSON *host_only = cJSON_GetObjectItemCaseSensitive(cookie, "hostOnly");
        bool include_subdomains = cJSON_IsFalse(host_only) ||
                                 (!cJSON_IsTrue(host_only) && domain[0] == '.');
        if (domain[0] == '.') domain++;
        if (!*domain) continue;
        bool secure = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cookie, "secure"));
        bool session = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cookie, "session"));
        bool http_only = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cookie, "httpOnly"));
        const cJSON *expiration = cJSON_GetObjectItemCaseSensitive(cookie, "expirationDate");
        if (!expiration) expiration = cJSON_GetObjectItemCaseSensitive(cookie, "expires");
        double expires = !session && cJSON_IsNumber(expiration) ? expiration->valuedouble : 0;
        if (expires == -1) expires = 0;
        if (!(expires >= 0 && expires <= 253402300799.0)) continue;
        valid++;
        if (expires != 0 && expires <= (double)time(NULL)) continue;

        size_t capacity = strlen(domain) + strlen(path) + strlen(name) + strlen(value) + 64;
        char *line = malloc(capacity);
        if (!line) continue;
        snprintf(line, capacity, "%s%s\t%s\t%s\t%s\t%lld\t%s\t%s",
                 http_only ? "#HttpOnly_" : "", domain, include_subdomains ? "TRUE" : "FALSE",
                 path, secure ? "TRUE" : "FALSE", (long long)expires, name, value);
        curl_easy_setopt(curl, CURLOPT_COOKIELIST, line);
        free(line);
    }
    bool ok = valid != 0 || cJSON_GetArraySize(cookies) == 0;
    cJSON_Delete(root);
    return ok;
}

static bool valid_netscape_row(char *line) {
    char *columns[7] = {line};
    int fields = 1;
    while (fields < 7) {
        char *tab = strchr(columns[fields - 1], '\t');
        if (!tab) break;
        *tab = '\0';
        columns[fields++] = tab + 1;
    }
    bool valid = fields == 7 && *columns[0] &&
                 (!strcmp(columns[1], "TRUE") || !strcmp(columns[1], "FALSE")) &&
                 columns[2][0] == '/' &&
                 (!strcmp(columns[3], "TRUE") || !strcmp(columns[3], "FALSE")) &&
                 *columns[4] && columns[4][strspn(columns[4], "0123456789")] == '\0' &&
                 *columns[5] && cookie_field(columns[5], " =;,") &&
                 cookie_field(columns[6], ";,");
    for (int i = 1; i < fields; i++) columns[i][-1] = '\t';
    return valid;
}

static bool load_netscape_cookies(CURL *curl, char *buf) {
    bool valid = false;
    for (char *line = buf; line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r') line[--len] = '\0';
        if (strncmp(line, "# Netscape HTTP Cookie File", 27) == 0)
            valid = true;
        if (*line && (*line != '#' || strncmp(line, "#HttpOnly_", 10) == 0)) {
            if (!valid_netscape_row(line)) {
                curl_easy_setopt(curl, CURLOPT_COOKIELIST, "ALL");
                return false;
            }
            curl_easy_setopt(curl, CURLOPT_COOKIELIST, line);
            valid = true;
        }
        line = next;
    }
    return valid;
}

void curl_apply_cookie_source(CURL *curl, const CookieSource *source) {
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");
    if (!source || !source->path[0]) return;
    if (source->format == COOKIE_JAR) {
        curl_easy_setopt(curl, CURLOPT_COOKIEFILE, source->path);
        curl_easy_setopt(curl, CURLOPT_COOKIEJAR, source->path);
        return;
    }

    FILE *file = fopen_utf8(source->path, "rb");
    char *buf = NULL;
    bool ok = false;
    if (file) {
        long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
        if (size >= 0 && size <= COOKIE_EXPORT_LIMIT && fseek(file, 0, SEEK_SET) == 0) {
            buf = malloc((size_t)size + 1);
            if (buf && fread(buf, 1, (size_t)size, file) == (size_t)size &&
                !memchr(buf, '\0', (size_t)size)) {
                buf[size] = '\0';
                char *start = buf;
                if (size >= 3 && memcmp(buf, "\xef\xbb\xbf", 3) == 0) start += 3;
                ok = source->format == COOKIE_EXPORT_JSON
                     ? load_json_cookies(curl, start, (size_t)(buf + size - start) + 1)
                     : load_netscape_cookies(curl, start);
            }
        }
        fclose(file);
    }
    free(buf);
    if (!ok) dm_log("[cookies] Invalid or unreadable cookie export: %s", source->path);
}
