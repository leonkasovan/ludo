#include "browser_ext.h"
#include "platform_utils.h"
#include "../third_party/cJSON/cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

/* Must match LUDO_HOST_NAME in browser_ext/src/native.js */
#define LUDO_HOST_NAME "com.ludo.download_manager"
#define LUDO_HOST_EXE  "wenativehost.exe"
#define LUDO_MANIFEST  LUDO_HOST_NAME ".json"

/* Derived from the "key" field in browser_ext/manifest.json: the id is the
 * first 128 bits of SHA-256 over the DER-encoded public key, hex mapped onto
 * a..p. Changing that key changes the id, so both must be updated together. */
#define LUDO_EXT_ID "jidabadbdocbfjnlneanlmlebkapnocn"
#define LUDO_FIREFOX_ID "ludo@leonkasovan.github.io"
#define LUDO_FIREFOX_MANIFEST LUDO_HOST_NAME ".firefox.json"

#ifdef _WIN32

/* One entry per supported browser.
 *
 * profile_root  — HKCU key the browser creates once it runs
 * legacy_root   — vendor updater key: present even if never launched
 *                 ("HKLM:" prefix means HKEY_LOCAL_MACHINE)
 * exe_paths     — environment-expanded candidates, first hit wins
 * reg_key       — HKCU NativeMessagingHosts key the browser reads
 * firefox       — use the Gecko host manifest instead of the Chromium one */
typedef struct {
    const char *label;
    const char *profile_root;
    const char *legacy_root;
    const char *exe_paths[4];
    const char *reg_key;
    int firefox;
} browser_probe_t;

static const browser_probe_t k_probes[] = {
    {
        "Google Chrome",
        "Software\\Google\\Chrome",
        "Software\\Google\\Update\\Clients\\{8A69D345-D564-463c-AFF1-A69D9E530F96}",
        {
            "%ProgramFiles%\\Google\\Chrome\\Application\\chrome.exe",
            "%ProgramFiles(x86)%\\Google\\Chrome\\Application\\chrome.exe",
            "%LOCALAPPDATA%\\Google\\Chrome\\Application\\chrome.exe",
            NULL
        },
        "Software\\Google\\Chrome\\NativeMessagingHosts\\" LUDO_HOST_NAME
    },
    {
        "Microsoft Edge",
        "Software\\Microsoft\\Edge",
        "HKLM:Software\\Microsoft\\EdgeUpdate\\Clients\\{56EB18F8-B008-4CBD-B6D2-8C97FE7E9062}",
        {
            "%ProgramFiles(x86)%\\Microsoft\\Edge\\Application\\msedge.exe",
            "%ProgramFiles%\\Microsoft\\Edge\\Application\\msedge.exe",
            "%LOCALAPPDATA%\\Microsoft\\Edge\\Application\\msedge.exe",
            NULL
        },
        "Software\\Microsoft\\Edge\\NativeMessagingHosts\\" LUDO_HOST_NAME
    },
    {
        "Brave",
        "Software\\BraveSoftware\\Brave-Browser",
        "Software\\BraveSoftware\\Update\\Clients\\{AFE6A462-C574-4B8A-AF43-4CC60DF4563B}",
        {
            "%ProgramFiles%\\BraveSoftware\\Brave-Browser\\Application\\brave.exe",
            "%ProgramFiles(x86)%\\BraveSoftware\\Brave-Browser\\Application\\brave.exe",
            "%LOCALAPPDATA%\\BraveSoftware\\Brave-Browser\\Application\\brave.exe",
            NULL
        },
        "Software\\BraveSoftware\\Brave-Browser\\NativeMessagingHosts\\" LUDO_HOST_NAME
    },
    {
        "Vivaldi",
        "Software\\Vivaldi",
        NULL,
        {
            "%ProgramFiles%\\Vivaldi\\Application\\vivaldi.exe",
            "%ProgramFiles(x86)%\\Vivaldi\\Application\\vivaldi.exe",
            "%LOCALAPPDATA%\\Vivaldi\\Application\\vivaldi.exe",
            NULL
        },
        "Software\\Vivaldi\\NativeMessagingHosts\\" LUDO_HOST_NAME
    },
    {
        "Opera",
        "Software\\Opera Software",
        NULL,
        {
            "%LOCALAPPDATA%\\Programs\\Opera\\opera.exe",
            "%ProgramFiles%\\Opera\\opera.exe",
            "%LOCALAPPDATA%\\Programs\\Opera GX\\opera.exe",
            NULL
        },
        "Software\\Opera Software\\NativeMessagingHosts\\" LUDO_HOST_NAME
    },
    {
        "Firefox / Firefox ESR",
        "Software\\Mozilla\\Firefox",
        "HKLM:Software\\Mozilla\\Mozilla Firefox",
        {
            "%ProgramFiles%\\Mozilla Firefox\\firefox.exe",
            "%ProgramFiles(x86)%\\Mozilla Firefox\\firefox.exe",
            "%LOCALAPPDATA%\\Mozilla Firefox\\firefox.exe",
            NULL
        },
        "Software\\Mozilla\\NativeMessagingHosts\\" LUDO_HOST_NAME,
        1
    }
};

#define PROBE_COUNT ((int)(sizeof(k_probes) / sizeof(k_probes[0])))

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int registry_key_exists(HKEY root, const char *subkey) {
    HKEY key;
    LONG rc;

    if (!subkey || !subkey[0]) return 0;
    rc = RegOpenKeyExA(root, subkey, 0, KEY_READ, &key);
    if (rc == ERROR_SUCCESS) {
        RegCloseKey(key);
        return 1;
    }
    return 0;
}

/* Accepts "HKLM:subkey" for machine-wide keys, plain "subkey" for HKCU. */
static int probe_key_exists(const char *leaf) {
    if (!leaf) return 0;
    if (strncmp(leaf, "HKLM:", 5) == 0)
        return registry_key_exists(HKEY_LOCAL_MACHINE, leaf + 5);
    return registry_key_exists(HKEY_CURRENT_USER, leaf);
}

static int file_exists_utf8(const char *path) {
    FILE *fp;

    if (!path || !path[0]) return 0;
    fp = fopen_utf8(path, "rb");
    if (!fp) return 0;
    fclose(fp);
    return 1;
}

static int expand_env_path(const char *pattern, char *out, size_t out_sz) {
    wchar_t *wpattern;
    wchar_t wexpanded[MAX_PATH * 2];
    DWORD n;
    int ok;

    if (!pattern || !out || out_sz == 0) return 0;
    out[0] = '\0';

    wpattern = utf8_to_wide_dup(pattern);
    if (!wpattern) return 0;

    n = ExpandEnvironmentStringsW(wpattern, wexpanded,
                                  (DWORD)(sizeof(wexpanded) / sizeof(wexpanded[0])));
    ok = (n > 0 && n < (DWORD)(sizeof(wexpanded) / sizeof(wexpanded[0])) &&
          wide_to_utf8(wexpanded, out, out_sz));

    free(wpattern);
    return ok;
}

/* A browser counts as installed when any signal is present. Checking only the
 * executable would miss per-user installs; checking only the profile key would
 * miss browsers installed but never launched. */
static int probe_browser_installed(const browser_probe_t *probe) {
    size_t i;
    char path[1024];

    if (probe_key_exists(probe->profile_root)) return 1;
    if (probe_key_exists(probe->legacy_root)) return 1;

    for (i = 0; i < sizeof(probe->exe_paths) / sizeof(probe->exe_paths[0]); i++) {
        if (!probe->exe_paths[i]) continue;
        if (expand_env_path(probe->exe_paths[i], path, sizeof(path)) &&
            file_exists_utf8(path))
            return 1;
    }
    return 0;
}

static int app_dir(char *out, size_t out_sz) {
    wchar_t module_path[1024];
    wchar_t *slash;
    DWORD cap = (DWORD)(sizeof(module_path) / sizeof(module_path[0]));
    DWORD len = GetModuleFileNameW(NULL, module_path, cap);

    if (len == 0 || len >= cap) return 0;
    slash = wcsrchr(module_path, L'\\');
    if (!slash) return 0;
    *slash = L'\0';
    return wide_to_utf8(module_path, out, out_sz);
}

/* Absolute path of the manifest this installation owns. */
static void expected_manifest_path(int firefox, char *out, size_t out_sz) {
    char dir[1024];
    int n;

    out[0] = '\0';
    if (!app_dir(dir, sizeof(dir))) return;
    n = snprintf(out, out_sz, "%s\\%s", dir,
                 firefox ? LUDO_FIREFOX_MANIFEST : LUDO_MANIFEST);
    if (n < 0 || (size_t)n >= out_sz) out[0] = '\0';
}

/* ------------------------------------------------------------------ */
/* Reading the existing entry                                          */
/* ------------------------------------------------------------------ */

/*
 * Read the default value of a NativeMessagingHosts key.
 * Returns 1 for a non-empty path, 0 if absent, or -1 if unreadable.
 */
static int read_registry_value(const char *subkey, char *out, size_t out_sz) {
    HKEY key;
    LONG rc;
    DWORD type = 0;
    wchar_t value[1024];
    DWORD size = sizeof(value);

    if (!out || out_sz == 0) return -1;
    out[0] = '\0';

    rc = RegOpenKeyExA(HKEY_CURRENT_USER, subkey, 0, KEY_QUERY_VALUE, &key);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return 0;
    if (rc != ERROR_SUCCESS) return -1;

    rc = RegQueryValueExW(key, NULL, NULL, &type, (LPBYTE)value, &size);
    RegCloseKey(key);

    if (rc == ERROR_FILE_NOT_FOUND) return 0;
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return -1;

    /* Registry strings are not guaranteed to be terminated. */
    value[size / sizeof(value[0]) < 1024 ? size / sizeof(value[0]) : 1023] = L'\0';
    if (!wide_to_utf8(value, out, out_sz)) return -1;
    return out[0] != '\0';
}

/* Compare Windows paths case-insensitively, including Unicode characters. */
static int same_path(const char *a, const char *b) {
    wchar_t *wa = utf8_to_wide_dup(a);
    wchar_t *wb = utf8_to_wide_dup(b);
    int equal = wa && wb && CompareStringOrdinal(wa, -1, wb, -1, TRUE) == CSTR_EQUAL;
    free(wa);
    free(wb);
    return equal;
}

static int expected_host_path(char *out, size_t cap) {
    char dir[1024];
    int n;
    if (!app_dir(dir, sizeof(dir))) return 0;
    n = snprintf(out, cap, "%s\\" LUDO_HOST_EXE, dir);
    return n > 0 && (size_t)n < cap;
}

static int json_string_is(const cJSON *item, const char *value) {
    return cJSON_IsString(item) && strcmp(item->valuestring, value) == 0;
}

/* Status checks the host, manifest contents, and the browser-specific ID. */
static int manifest_is_current(const browser_probe_t *probe, const char *path) {
    char expected[1024], host[1024], contents[4096];
    FILE *fp;
    size_t n;
    cJSON *root;
    const cJSON *exe, *allowed;
    int valid;

    expected_manifest_path(probe->firefox, expected, sizeof(expected));
    if (!expected[0] || !same_path(path, expected) ||
        !expected_host_path(host, sizeof(host)) || !file_exists_utf8(host)) return 0;
    fp = fopen_utf8(path, "rb");
    if (!fp) return 0;
    n = fread(contents, 1, sizeof(contents) - 1, fp);
    valid = feof(fp) && !ferror(fp) && !memchr(contents, '\0', n);
    fclose(fp);
    if (!valid) return 0;
    contents[n] = '\0';
    root = cJSON_ParseWithOpts(contents, NULL, 1);
    exe = cJSON_GetObjectItemCaseSensitive(root, "path");
    allowed = cJSON_GetObjectItemCaseSensitive(root,
                  probe->firefox ? "allowed_extensions" : "allowed_origins");
    valid = json_string_is(cJSON_GetObjectItemCaseSensitive(root, "name"), LUDO_HOST_NAME) &&
            json_string_is(cJSON_GetObjectItemCaseSensitive(root, "type"), "stdio") &&
            cJSON_IsString(exe) && same_path(exe->valuestring, host) &&
            cJSON_IsArray(allowed) && cJSON_GetArraySize(allowed) == 1 &&
            json_string_is(cJSON_GetArrayItem(allowed, 0), probe->firefox ? LUDO_FIREFOX_ID :
                           "chrome-extension://" LUDO_EXT_ID "/");
    cJSON_Delete(root);
    return valid;
}

typedef enum {
    ENTRY_ABSENT = 0,   /* no registry value                     */
    ENTRY_CURRENT,      /* value present, manifest valid         */
    ENTRY_STALE         /* value present, manifest missing/moved */
} entry_state_t;

static entry_state_t inspect_entry(const browser_probe_t *probe,
                                   char *path_out, size_t path_sz) {
    char value[1024];
    int result = read_registry_value(probe->reg_key, value, sizeof(value));

    if (result <= 0) {
        if (path_out && path_sz) path_out[0] = '\0';
        return result == 0 ? ENTRY_ABSENT : ENTRY_STALE;
    }

    if (path_out && path_sz) snprintf(path_out, path_sz, "%s", value);
    return manifest_is_current(probe, value) ? ENTRY_CURRENT : ENTRY_STALE;
}

/* ------------------------------------------------------------------ */
/* Writing                                                             */
/* ------------------------------------------------------------------ */

/* "C:\a\b" -> "C:\\a\\b", which is what a JSON string needs. */
static void json_escape_backslashes(const char *src, char *dst, size_t dst_sz) {
    size_t i = 0;
    const char *p;

    if (!dst || dst_sz == 0) return;
    for (p = src; p && *p && i + 2 < dst_sz; p++) {
        if (*p == '\\') dst[i++] = '\\';
        dst[i++] = *p;
    }
    dst[i] = '\0';
}

/* Write the manifest only when its content would actually change, so a repeated
 * register does not touch mtime for nothing. */
static int write_host_manifest(int firefox, char *manifest_path, size_t manifest_sz) {
    char host_exe[1024];
    char host_exe_json[2048];
    char json[3072];
    char existing[3072];
    FILE *fp;
    size_t len = 0;

    expected_manifest_path(firefox, manifest_path, manifest_sz);
    if (!manifest_path[0] || !expected_host_path(host_exe, sizeof(host_exe)) ||
        !file_exists_utf8(host_exe)) return 0;
    json_escape_backslashes(host_exe, host_exe_json, sizeof(host_exe_json));

    snprintf(json, sizeof(json),
             "{\n"
             "  \"name\": \"" LUDO_HOST_NAME "\",\n"
             "  \"description\": \"Ludo Download Manager native messaging host\",\n"
             "  \"path\": \"%s\",\n"
             "  \"type\": \"stdio\",\n"
             "  \"%s\": [\"%s\"]\n"
             "}\n",
             host_exe_json, firefox ? "allowed_extensions" : "allowed_origins",
             firefox ? LUDO_FIREFOX_ID : "chrome-extension://" LUDO_EXT_ID "/");

    len = strlen(json);

    fp = fopen_utf8(manifest_path, "rb");
    if (fp) {
        size_t got = fread(existing, 1, sizeof(existing) - 1, fp);
        fclose(fp);
        existing[got] = '\0';
        if (got == len && memcmp(existing, json, len) == 0)
            return 1; /* already identical */
    }

    fp = fopen_utf8(manifest_path, "wb");
    if (!fp) return 0;
    if (fwrite(json, 1, len, fp) != len) {
        fclose(fp);
        return 0;
    }
    return fclose(fp) == 0;
}

static int register_registry_value(const char *subkey, const char *manifest_path) {
    HKEY key;
    LONG rc;

    rc = RegCreateKeyExA(HKEY_CURRENT_USER, subkey, 0, NULL,
                         REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &key, NULL);
    if (rc != ERROR_SUCCESS) return 0;

    wchar_t *value = utf8_to_wide_dup(manifest_path);
    rc = value ? RegSetValueExW(key, NULL, 0, REG_SZ, (const BYTE *)value,
                                (DWORD)((wcslen(value) + 1) * sizeof(*value)))
               : ERROR_INVALID_DATA;
    free(value);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

/* Delete the value, then the key itself when nothing else lives in it.
 * Returns 1 when something was actually removed. */
static int remove_registry_entry(const char *subkey) {
    HKEY key;
    LONG rc;
    DWORD subkeys = 0;
    DWORD values = 0;
    int removed = 0;

    rc = RegOpenKeyExA(HKEY_CURRENT_USER, subkey, 0, KEY_READ | KEY_WRITE, &key);
    if (rc != ERROR_SUCCESS) return 0;

    rc = RegDeleteValueA(key, NULL);
    if (rc == ERROR_SUCCESS) removed = 1;

    /* Remove the now-empty per-host key so the parent stays tidy. Only when no
     * sibling host is registered under the same vendor. */
    if (RegQueryInfoKeyA(key, NULL, NULL, NULL, &subkeys, NULL, NULL,
                         &values, NULL, NULL, NULL, NULL) == ERROR_SUCCESS &&
        subkeys == 0 && values == 0) {
        RegCloseKey(key);
        if (RegDeleteKeyA(HKEY_CURRENT_USER, subkey) == ERROR_SUCCESS)
            removed = 1;
    } else {
        RegCloseKey(key);
    }

    return removed;
}

/* ------------------------------------------------------------------ */
/* Report helpers                                                      */
/* ------------------------------------------------------------------ */

static void summary_append(char *buf, size_t buf_sz, const char *line) {
    size_t used;

    if (!buf || buf_sz == 0 || !line) return;
    used = strlen(buf);
    if (used + strlen(line) + 3 > buf_sz) return;
    strcat(buf, line);
    strcat(buf, "\r\n");
}

static void summary_appendf(char *buf, size_t buf_sz, const char *fmt, const char *arg) {
    char line[1400];
    snprintf(line, sizeof(line), fmt, arg ? arg : "");
    summary_append(buf, buf_sz, line);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

int browser_ext_detected_count(void) {
    int count = 0;
    int i;

    for (i = 0; i < PROBE_COUNT; i++) {
        if (probe_browser_installed(&k_probes[i])) count++;
    }
    return count;
}

int browser_ext_existing_entry_count(void) {
    int count = 0;
    int i;

    for (i = 0; i < PROBE_COUNT; i++) {
        if (inspect_entry(&k_probes[i], NULL, 0) != ENTRY_ABSENT) count++;
    }
    return count;
}

int browser_ext_status(char *summary, size_t summary_sz) {
    char manifest[1024];
    char entry[1024];
    int valid = 0;
    int installed = 0;
    int i;

    if (summary && summary_sz) summary[0] = '\0';

    for (int family = 0; family < 2; family++) {
        expected_manifest_path(family, manifest, sizeof(manifest));
        if (manifest[0]) summary_appendf(summary, summary_sz, "Host manifest: %s", manifest);
    }
    summary_append(summary, summary_sz, "");

    for (i = 0; i < PROBE_COUNT; i++) {
        const browser_probe_t *probe = &k_probes[i];
        entry_state_t state;
        char label[160];

        if (!probe_browser_installed(probe)) continue;
        installed++;

        state = inspect_entry(probe, entry, sizeof(entry));
        switch (state) {
        case ENTRY_CURRENT:
            valid++;
            snprintf(label, sizeof(label), "  [ok]      %s", probe->label);
            break;
        case ENTRY_STALE:
            snprintf(label, sizeof(label),
                     "  [stale]   %s -> %s", probe->label,
                     file_exists_utf8(entry) ? entry : "(missing manifest)");
            break;
        default:
            snprintf(label, sizeof(label), "  [none]    %s", probe->label);
            break;
        }
        summary_append(summary, summary_sz, label);
    }

    summary_append(summary, summary_sz, "");
    if (installed == 0) {
        summary_append(summary, summary_sz,
                       "No supported browser detected.\n"
                       "Supported: Chrome, Edge, Brave, Vivaldi, Opera, Firefox/ESR.");
    } else {
        char line[256];
        snprintf(line, sizeof(line), "%d installed, %d registered.", installed, valid);
        summary_append(summary, summary_sz, line);
    }

    return valid;
}

int browser_ext_register(char *summary, size_t summary_sz) {
    char manifests[2][1024];
    int ready[2] = {0, 0};
    int valid = 0;
    int detected = 0;
    int i;

    if (summary && summary_sz) summary[0] = '\0';

    for (i = 0; i < PROBE_COUNT; i++) {
        const browser_probe_t *probe = &k_probes[i];
        entry_state_t state;
        char label[160];

        if (!probe_browser_installed(probe)) continue;
        detected++;

        /* Check before writing: an entry that already points at this install is
         * left untouched, so re-running the menu item is a no-op. */
        int family = probe->firefox;
        if (!ready[family]) {
            ready[family] = write_host_manifest(family, manifests[family], sizeof(manifests[family])) ? 1 : -1;
            if (ready[family] > 0)
                summary_appendf(summary, summary_sz, "Host manifest: %s", manifests[family]);
        }
        if (ready[family] < 0) {
            summary_appendf(summary, summary_sz, "  [fail]    %s (could not write host manifest)", probe->label);
            continue;
        }
        state = inspect_entry(probe, NULL, 0);

        if (state == ENTRY_CURRENT) {
            valid++;
            snprintf(label, sizeof(label), "  [ok]      %s (already registered)",
                     probe->label);
            summary_append(summary, summary_sz, label);
            continue;
        }

        if (register_registry_value(probe->reg_key, manifests[family])) {
            valid++;
            snprintf(label, sizeof(label), "  [added]   %s", probe->label);
        } else {
            snprintf(label, sizeof(label), "  [fail]    %s", probe->label);
        }
        summary_append(summary, summary_sz, label);
    }

    summary_append(summary, summary_sz, "");
    if (detected == 0) {
        summary_append(summary, summary_sz,
                       "No supported browser detected.\n"
                       "Supported: Chrome, Edge, Brave, Vivaldi, Opera, Firefox/ESR.");
    } else if (valid == detected) {
        char line[256];
        snprintf(line, sizeof(line), "%d of %d browser(s) registered.", valid, detected);
        summary_append(summary, summary_sz, line);
    } else {
        char line[256];
        snprintf(line, sizeof(line), "%d of %d browser(s) registered — see [fail] above.",
                 valid, detected);
        summary_append(summary, summary_sz, line);
    }

    return valid;
}

int browser_ext_unregister(char *summary, size_t summary_sz) {
    char manifests[2][1024];
    int removed = 0;
    int present = 0;
    int i;

    if (summary && summary_sz) summary[0] = '\0';
    for (int family = 0; family < 2; family++)
        expected_manifest_path(family, manifests[family], sizeof(manifests[family]));

    for (i = 0; i < PROBE_COUNT; i++) {
        const browser_probe_t *probe = &k_probes[i];
        char label[160];
        char entry[1024];
        const char *owned = manifests[probe->firefox];

        /* Check the registry even for uninstalled browsers, but leave
         * registrations for another Ludo installation untouched. */
        int result = read_registry_value(probe->reg_key, entry, sizeof(entry));
        if (result < 0) {
            summary_appendf(summary, summary_sz, "  [fail]    %s (unreadable registry entry)", probe->label);
            continue;
        }
        if (!result) continue;
        if (!owned[0] || !same_path(entry, owned)) {
            summary_appendf(summary, summary_sz, "  [kept]    %s (another installation)", probe->label);
            continue;
        }

        present++;
        if (remove_registry_entry(probe->reg_key)) {
            removed++;
            snprintf(label, sizeof(label), "  [removed] %s", probe->label);
        } else {
            snprintf(label, sizeof(label), "  [fail]    %s", probe->label);
        }
        summary_append(summary, summary_sz, label);
    }

    /* Remove the manifest itself, but only when no browser still points at it. */
    for (int family = 0; family < 2; family++) {
        const char *manifest = manifests[family];
        int still_used = 0;
        if (!manifest[0]) continue;
        for (i = 0; i < PROBE_COUNT; i++) {
            char entry[1024];
            int result = read_registry_value(k_probes[i].reg_key, entry, sizeof(entry));
            if (result < 0 || (result > 0 && same_path(entry, manifest))) {
                still_used = 1;
                break;
            }
        }
        if (!still_used && file_exists_utf8(manifest)) {
            wchar_t *path = utf8_to_wide_dup(manifest);
            if (path && DeleteFileW(path))
                summary_appendf(summary, summary_sz, "  [removed] %s", manifest);
            else
                summary_appendf(summary, summary_sz, "  [fail]    %s", manifest);
            free(path);
        }
    }

    summary_append(summary, summary_sz, "");
    if (present == 0) {
        summary_append(summary, summary_sz, "No browser entries pointed to this Ludo installation.");
    } else {
        char line[256];
        snprintf(line, sizeof(line), "%d of %d entr%s removed.", removed, present,
                 present == 1 ? "y" : "ies");
        summary_append(summary, summary_sz, line);
    }

    return removed;
}

#else /* !_WIN32 */

int browser_ext_detected_count(void) {
    return 0;
}

int browser_ext_existing_entry_count(void) {
    return 0;
}

int browser_ext_status(char *summary, size_t summary_sz) {
    if (summary && summary_sz)
        snprintf(summary, summary_sz,
                 "Browser extension registration is only supported on Windows.");
    return 0;
}

int browser_ext_register(char *summary, size_t summary_sz) {
    return browser_ext_status(summary, summary_sz);
}

int browser_ext_unregister(char *summary, size_t summary_sz) {
    return browser_ext_status(summary, summary_sz);
}

#endif /* _WIN32 */
