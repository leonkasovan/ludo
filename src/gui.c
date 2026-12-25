#include "gui.h"
#include "lua_engine.h"
#include "http_module.h"
#include "ludo_module.h"
#include "../third_party/libuilua/libuilua.h"
#include "../third_party/lua-5.2.4/src/lua.h"
#include "../third_party/lua-5.2.4/src/lauxlib.h"
#include "../third_party/lua-5.2.4/src/lualib.h"
#include "download_manager.h"
#include "config.h"
#include "browser_ext.h"
#include "thread_queue.h"
#include "ui.h"
#include "version.h"
#include "dm_log.h"
#include <curl/curl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <stdatomic.h>

#if defined(__linux__) || defined(__unix__)
#include <gtk/gtk.h>
#include <dirent.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include "ui_windows.h"

#define IDI_APP_ICON 101

static void set_toolbar_button_icon(uiButton *button, const char *icon);
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                            */
/* ------------------------------------------------------------------ */

#define DOWNLOAD_ROWS_INITIAL 64

#define ICON_ADD      "add.png"
#define ICON_MINUS    "minus.png"
#define ICON_COPY     "copy.png"
#define ICON_PAUSE    "pause.png"
#define ICON_RESUME   "resume.png"
#define ICON_REMOVE   "remove.png"
#define ICON_PLUGIN   "plugin.png"
#define ICON_SETTING  "setting.png"
#define ICON_HTTP     "http.png"
#define ICON_LUA      "lua.png"
#define ICON_ABOUT    "about.png"

#define TOOLBAR_BUTTON_SIZE 40

#include "platform_utils.h"

/* ------------------------------------------------------------------ */
/* Sound Helper                                                         */
/* ------------------------------------------------------------------ */
#ifdef _WIN32
#include <mmsystem.h>
/* NOTE: You must link against winmm.lib (e.g., add -lwinmm to your Makefile) */
static void play_sound(const char *filepath) {
    if (!filepath || filepath[0] == '\0') {
        gui_log(LOG_WARNING, "play_sound: empty filepath");
        return;
    }
    // gui_log(LOG_INFO, "play_sound: attempting to play: %s", filepath);

    /* Check file existence using the UTF-8 aware fopen helper */
    FILE *f = fopen_utf8(filepath, "rb");
    if (!f) {
        gui_log(LOG_WARNING, "play_sound: file not found: %s", filepath);
    } else {
        fclose(f);
    }

    wchar_t *wpath = utf8_to_wide_dup(filepath);
    BOOL ok = FALSE;
    if (wpath) {
        /* SND_ASYNC plays sound in background, SND_NODEFAULT prevents beep on missing file */
        ok = PlaySoundW(wpath, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
        free(wpath);
    } else {
        ok = PlaySoundA(filepath, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
    }

    if (!ok) {
        DWORD err = GetLastError();
        gui_log(LOG_ERROR, "play_sound: PlaySound failed for %s (res=%d, GetLastError=%lu)", filepath, (int)ok, (unsigned long)err);
    } else {
        // gui_log(LOG_INFO, "play_sound: PlaySound succeeded for %s", filepath);
    }
}
#elif defined(__APPLE__)
static void play_sound(const char *filepath) {
    if (!filepath || filepath[0] == '\0') {
        gui_log(LOG_WARNING, "play_sound: empty filepath");
        return;
    }
    // gui_log(LOG_INFO, "play_sound: attempting to play: %s", filepath);

    FILE *f = fopen_utf8(filepath, "rb");
    if (!f) {
        gui_log(LOG_WARNING, "play_sound: file not found: %s", filepath);
    } else {
        fclose(f);
    }

    char cmd[2048];
    /* afplay is the native macOS command-line audio player */
    snprintf(cmd, sizeof(cmd), "afplay \"%s\" >/dev/null 2>&1 &", filepath);
    int rc = system(cmd);
    if (rc == -1) {
        gui_log(LOG_ERROR, "play_sound: failed to execute afplay for %s", filepath);
    } else {
        gui_log(LOG_INFO, "play_sound: executed: %s (rc=%d)", filepath, rc);
    }
}
#else
static void play_sound(const char *filepath) {
    if (!filepath || filepath[0] == '\0') {
        gui_log(LOG_WARNING, "play_sound: empty filepath");
        return;
    }
    // gui_log(LOG_INFO, "play_sound: attempting to play: %s", filepath);

    FILE *f = fopen_utf8(filepath, "rb");
    if (!f) {
        gui_log(LOG_WARNING, "play_sound: file not found: %s", filepath);
    } else {
        fclose(f);
    }

    /* aplay is standard for ALSA. paplay can be used for PulseAudio.
       Running it with '&' ensures it doesn't block the GUI thread. */
    char *args[] = { "aplay", "-q", (char *)filepath, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "aplay", NULL, NULL, args, environ) != 0) {
        gui_log(LOG_ERROR, "play_sound: failed to execute aplay/paplay for %s", filepath);
    } else {
        // gui_log(LOG_INFO, "play_sound: executed aplay/paplay for %s (pid=%d)", filepath, (int)pid);
    }
}
#endif

/* ------------------------------------------------------------------ */
/* Download row UI element                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    DownloadStatus  status;
    int             selected;      /* checkbox selection state */
} DownloadRow;

/* Table model for downloads */
static uiTableModel *g_downloads_model = NULL;
static uiTable *g_downloads_table = NULL;
static uiTableModelHandler g_downloads_mh;

/* Context structs for test windows (file scope so callbacks may be static) */
typedef struct HttpTestCtx {
    uiEntry *url_entry;
    uiMultilineEntry *header_entry;
    uiMultilineEntry *header_resp_entry;
    uiMultilineEntry *output_entry;
    uiWindow *win;
} HttpTestCtx;

typedef struct {
    uiWindow *win;
    uiMultilineEntry *urls_entry;
} AddUrlsCtx;

typedef struct {
    char name[256];
    char path[1024];
} SnippetEntry;

/* ------------------------------------------------------------------ */
/* Tool script registry (populated before setup_menus)                 */
/* ------------------------------------------------------------------ */

#define MAX_TOOL_SCRIPTS 32

typedef struct {
    char name[256];       /* display name (filename without .lua) */
    char path[1024];      /* absolute path to .lua file */
    char submenu[256];    /* subdirectory name, or "" if directly in tools/ */
} ToolScriptEntry;

static ToolScriptEntry g_tool_scripts[MAX_TOOL_SCRIPTS];
static int g_tool_script_count = 0;

static void trim_tool_name(const char *filename, char *out, size_t out_sz) {
    size_t len = strlen(filename);
    if (len > 4 && strcmp(filename + len - 4, ".lua") == 0)
        len -= 4;
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, filename, len);
    out[len] = '\0';
}

static void scan_tools_directory(const char *tools_dir) {
    g_tool_script_count = 0;

#ifdef _WIN32
    wchar_t *tools_dir_w = utf8_to_wide_dup(tools_dir);
    wchar_t pattern[1024];
    WIN32_FIND_DATAW fd;
    HANDLE hFind;

    if (!tools_dir_w) return;

    /* First pass: list all entries in tools_dir/ */
    if (_snwprintf(pattern, 1024, L"%ls\\*", tools_dir_w) < 0) {
        free(tools_dir_w);
        return;
    }
    hFind = FindFirstFileW(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        free(tools_dir_w);
        return;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;

        char name_utf8[512];
        if (!wide_to_utf8(fd.cFileName, name_utf8, sizeof(name_utf8)))
            continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            /* Scan inside subdirectory for *.lua */
            wchar_t sub_pattern[1024];
            WIN32_FIND_DATAW sub_fd;
            HANDLE hSub;

            if (_snwprintf(sub_pattern, 1024, L"%ls\\%ls\\*.lua", tools_dir_w, fd.cFileName) < 0)
                continue;
            hSub = FindFirstFileW(sub_pattern, &sub_fd);
            if (hSub == INVALID_HANDLE_VALUE)
                continue;
            do {
                if (sub_fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    continue;
                if (g_tool_script_count >= MAX_TOOL_SCRIPTS)
                    break;

                char sub_name[512];
                if (!wide_to_utf8(sub_fd.cFileName, sub_name, sizeof(sub_name)))
                    continue;

                ToolScriptEntry *e = &g_tool_scripts[g_tool_script_count];
                trim_tool_name(sub_name, e->name, sizeof(e->name));
                snprintf(e->path, sizeof(e->path), "%s\\%s\\%s",
                         tools_dir, name_utf8, sub_name);
                strncpy(e->submenu, name_utf8, sizeof(e->submenu) - 1);
                e->submenu[sizeof(e->submenu) - 1] = '\0';
                g_tool_script_count++;
            } while (FindNextFileW(hSub, &sub_fd) && g_tool_script_count < MAX_TOOL_SCRIPTS);
            FindClose(hSub);
        } else {
            /* File directly in tools/ — only .lua files */
            size_t nlen = strlen(name_utf8);
            if (nlen < 5 || strcmp(name_utf8 + nlen - 4, ".lua") != 0)
                continue;
            if (g_tool_script_count >= MAX_TOOL_SCRIPTS)
                break;

            ToolScriptEntry *e = &g_tool_scripts[g_tool_script_count];
            trim_tool_name(name_utf8, e->name, sizeof(e->name));
            snprintf(e->path, sizeof(e->path), "%s\\%s", tools_dir, name_utf8);
            e->submenu[0] = '\0';
            g_tool_script_count++;
        }
    } while (FindNextFileW(hFind, &fd) && g_tool_script_count < MAX_TOOL_SCRIPTS);
    FindClose(hFind);
    free(tools_dir_w);
#else
    DIR *dir = opendir(tools_dir);
    struct dirent *ent;

    if (!dir) return;

    while ((ent = readdir(dir))) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;

        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", tools_dir, ent->d_name);

        struct stat st;
        if (stat(full, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            /* Scan inside subdirectory for *.lua */
            char subdir[1024];
            snprintf(subdir, sizeof(subdir), "%s/%s", tools_dir, ent->d_name);

            DIR *sub = opendir(subdir);
            if (!sub) continue;

            struct dirent *subent;
            while ((subent = readdir(sub))) {
                size_t nlen = strlen(subent->d_name);
                if (nlen < 5) continue;
                if (strcmp(subent->d_name + nlen - 4, ".lua") != 0) continue;
                if (g_tool_script_count >= MAX_TOOL_SCRIPTS) break;

                ToolScriptEntry *e = &g_tool_scripts[g_tool_script_count];
                trim_tool_name(subent->d_name, e->name, sizeof(e->name));
                snprintf(e->path, sizeof(e->path), "%s/%s/%s",
                         tools_dir, ent->d_name, subent->d_name);
                strncpy(e->submenu, ent->d_name, sizeof(e->submenu) - 1);
                e->submenu[sizeof(e->submenu) - 1] = '\0';
                g_tool_script_count++;
            }
            closedir(sub);
        } else {
            /* File directly in tools/ — only .lua files */
            size_t nlen = strlen(ent->d_name);
            if (nlen < 5) continue;
            if (strcmp(ent->d_name + nlen - 4, ".lua") != 0) continue;
            if (g_tool_script_count >= MAX_TOOL_SCRIPTS) break;

            ToolScriptEntry *e = &g_tool_scripts[g_tool_script_count];
            trim_tool_name(ent->d_name, e->name, sizeof(e->name));
            snprintf(e->path, sizeof(e->path), "%s/%s", tools_dir, ent->d_name);
            e->submenu[0] = '\0';
            g_tool_script_count++;
        }
    }
    closedir(dir);
#endif
}

typedef struct LuaTestCtx LuaTestCtx;

typedef struct {
    uiTableModelHandler handler;
    LuaTestCtx *ctx;
} SnippetTableModel;

typedef struct LuaTestCtx {
    uiMultilineEntry *script_entry;
    uiMultilineEntry *output_entry;
    uiWindow *win;
    uiTableModel *snippet_model;
    uiTable *snippet_table;
    SnippetTableModel snippet_model_handler;
    SnippetEntry *snippets;
    int snippet_count;
} LuaTestCtx;

static HttpTestCtx *g_active_http_test_ctx = NULL;
static LuaTestCtx  *g_active_lua_test_ctx  = NULL;
static AddUrlsCtx  *g_active_add_urls_ctx  = NULL;

/* ------------------------------------------------------------------ */
/* GUI state                                                            */
/* ------------------------------------------------------------------ */

static struct {
    uiWindow        *window;
    uiEntry         *url_entry;
    uiButton        *tb_add;
    uiButton        *tb_pause;
    uiButton        *tb_resume;
    uiButton        *tb_remove;
    uiButton        *tb_plugin;
    uiButton        *tb_setting;
    uiButton        *tb_http;
    uiButton        *tb_lua;
    uiButton        *tb_about;
    uiBox           *downloads_box; /* vbox; one row per download       */
    uiTable         *log_table;
    uiTableModel    *log_model;
    uiButton        *log_copy;

    DownloadRow     *rows;
    int              row_count;
    int              row_capacity;
    int              active_download_id;
    int              shutdown_requested;
    ludo_thread_t    url_worker;
    int              url_worker_started;

#ifdef _WIN32
    HICON            app_icon;
    int              app_icon_from_file;
#endif
} g_gui;

/* Task queue shared with worker threads (initialised in main.c) */
extern TaskQueue g_url_queue;

static const LudoGuiWindowId g_main_window_config_id = LUDO_GUI_WINDOW_MAIN;
static const LudoGuiWindowId g_add_urls_window_config_id = LUDO_GUI_WINDOW_ADD_URLS;
static const LudoGuiWindowId g_http_test_window_config_id = LUDO_GUI_WINDOW_HTTP_TEST;
static const LudoGuiWindowId g_lua_test_window_config_id = LUDO_GUI_WINDOW_LUA_TEST;

static const LudoGuiWindowConfig *gui_window_config(LudoGuiWindowId window_id) {
    const LudoConfig *cfg = ludo_config_get();

    if (!cfg) return NULL;

    switch (window_id) {
    case LUDO_GUI_WINDOW_MAIN:
        return &cfg->gui.main_window;
    case LUDO_GUI_WINDOW_ADD_URLS:
        return &cfg->gui.add_urls_window;
    case LUDO_GUI_WINDOW_HTTP_TEST:
        return &cfg->gui.http_test_window;
    case LUDO_GUI_WINDOW_LUA_TEST:
        return &cfg->gui.lua_test_window;
    default:
        return NULL;
    }
}

static const int *gui_table_widths(LudoGuiTableId table_id, size_t *count) {
    const LudoConfig *cfg = ludo_config_get();

    if (count) *count = 0;
    if (!cfg) return NULL;

    switch (table_id) {
    case LUDO_GUI_TABLE_DOWNLOADS:
        if (count) *count = LUDO_GUI_DOWNLOADS_TABLE_COLUMN_COUNT;
        return cfg->gui.downloads_table_widths;
    case LUDO_GUI_TABLE_SNIPPETS:
        if (count) *count = LUDO_GUI_SNIPPET_TABLE_COLUMN_COUNT;
        return cfg->gui.snippet_table_widths;
    default:
        return NULL;
    }
}

static void gui_get_window_size(LudoGuiWindowId window_id,
                                int default_width,
                                int default_height,
                                int *width,
                                int *height) {
    const LudoGuiWindowConfig *window_cfg = gui_window_config(window_id);

    if (width) *width = window_cfg ? window_cfg->width : default_width;
    if (height) *height = window_cfg ? window_cfg->height : default_height;
}

static void gui_apply_window_position(uiWindow *window, LudoGuiWindowId window_id) {
    const LudoGuiWindowConfig *window_cfg;

    if (!window) return;

    window_cfg = gui_window_config(window_id);
    if (!window_cfg) return;
    if (window_cfg->pos_x == -1 && window_cfg->pos_y == -1) return;

    uiWindowSetPosition(window, window_cfg->pos_x, window_cfg->pos_y);
}

static void gui_capture_window_geometry(uiWindow *window, LudoGuiWindowId window_id) {
    int width = 0;
    int height = 0;
    int pos_x = 0;
    int pos_y = 0;

    if (!window) return;

    uiWindowContentSize(window, &width, &height);
    if (width > 0 && height > 0) {
        ludo_config_set_window_size(window_id, width, height);
    }

    uiWindowPosition(window, &pos_x, &pos_y);
    ludo_config_set_window_position(window_id, pos_x, pos_y);
}

static void gui_apply_table_widths(uiTable *table, LudoGuiTableId table_id) {
    size_t column_count = 0;
    const int *widths = gui_table_widths(table_id, &column_count);

    if (!table || !widths) return;

    for (size_t column = 0; column < column_count; column++) {
        if (widths[column] > 0) {
            uiTableColumnSetWidth(table, (int)column, widths[column]);
        }
    }
}

static void gui_capture_table_widths(uiTable *table, LudoGuiTableId table_id) {
    size_t column_count = 0;
    const int *widths = gui_table_widths(table_id, &column_count);

    if (!table || !widths) return;

    for (size_t column = 0; column < column_count; column++) {
        int width = uiTableColumnWidth(table, (int)column);
        if (width > 0) {
            ludo_config_set_table_column_width(table_id, (int)column, width);
        }
    }
}

static void on_window_position_changed(uiWindow *window, void *data) {
    const LudoGuiWindowId *window_id = (const LudoGuiWindowId *)data;

    if (!window_id) return;
    gui_capture_window_geometry(window, *window_id);
}

static void on_window_content_size_changed(uiWindow *window, void *data) {
    const LudoGuiWindowId *window_id = (const LudoGuiWindowId *)data;

    if (!window_id) return;
    gui_capture_window_geometry(window, *window_id);
}

static void gui_enable_window_persistence(uiWindow *window, const LudoGuiWindowId *window_id) {
    if (!window || !window_id) return;

    gui_apply_window_position(window, *window_id);
    uiWindowOnPositionChanged(window, on_window_position_changed, (void *)window_id);
    uiWindowOnContentSizeChanged(window, on_window_content_size_changed, (void *)window_id);
}

static void persist_main_window_state(void) {
    gui_capture_window_geometry(g_gui.window, LUDO_GUI_WINDOW_MAIN);
    gui_capture_table_widths(g_downloads_table, LUDO_GUI_TABLE_DOWNLOADS);
    ludo_config_save();
}

static void persist_add_urls_window_state(uiWindow *window) {
    gui_capture_window_geometry(window, LUDO_GUI_WINDOW_ADD_URLS);
    ludo_config_save();
}

static void persist_http_test_window_state(uiWindow *window) {
    gui_capture_window_geometry(window, LUDO_GUI_WINDOW_HTTP_TEST);
    ludo_config_save();
}

static void persist_lua_test_window_state(LuaTestCtx *ctx) {
    if (!ctx) return;

    gui_capture_window_geometry(ctx->win, LUDO_GUI_WINDOW_LUA_TEST);
    gui_capture_table_widths(ctx->snippet_table, LUDO_GUI_TABLE_SNIPPETS);
    ludo_config_save();
}

/* ------------------------------------------------------------------ */
/* Worker thread: pulls URLs, drives Lua engine                         */
/* ------------------------------------------------------------------ */

static void *url_worker_thread(void *arg) {
    (void)arg;
    URLTask task;
    lua_State *L = lua_engine_create_state();
    if (!L) {
        gui_log(LOG_ERROR, "[url_worker] failed to create Lua state");
        return NULL;
    }
    while (task_queue_pop(&g_url_queue, &task)) {
        int handled = lua_engine_process_url_l(L, task.url);
        if (!handled) {
            /* No plugin matched: attempt a direct download */
            char msg[512];
            snprintf(msg, sizeof(msg),
                     "[ludo] No plugin for URL — starting direct download: %.440s",
                     task.url);
            gui_log(LOG_INFO, "%s", msg);
            download_manager_add(task.url,
                                 download_manager_get_output_dir(),
                                 DOWNLOAD_NOW,
                                 NULL,
                                 NULL,
                                 NULL,  /* extra_headers */
                                 NULL,  /* post_data */
                                 NULL,  /* cookie_file */
                                 NULL);
        }
    }
    lua_engine_close_state(L);
    return NULL;
}

/* Helper function to get clipboard text */
static char *get_clipboard_text(void) {
    char *clipboard_text = NULL;
#ifdef _WIN32
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) && !IsClipboardFormatAvailable(CF_TEXT)) return NULL;
    if (!OpenClipboard(NULL)) return NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        wchar_t *wtext = (wchar_t *)GlobalLock(h);
        if (wtext) {
            int needed = WideCharToMultiByte(CP_UTF8, 0, wtext, -1, NULL, 0, NULL, NULL);
            if (needed > 0) {
                clipboard_text = (char *)malloc((size_t)needed);
                if (clipboard_text) WideCharToMultiByte(CP_UTF8, 0, wtext, -1, clipboard_text, needed, NULL, NULL);
            }
            GlobalUnlock(h);
        }
    } else {
        HANDLE h2 = GetClipboardData(CF_TEXT);
        if (h2) {
            char *ansi = (char *)GlobalLock(h2);
            if (ansi) {
                clipboard_text = _strdup(ansi);
                GlobalUnlock(h2);
            }
        }
    }
    CloseClipboard();
#elif defined(__linux__) || defined(__unix__)
    gchar *txt = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    if (txt) clipboard_text = txt; /* gtk memory handled properly when freed below */
#endif    
    return clipboard_text;
}

static void free_clipboard_text(char *text) {
#ifdef _WIN32
    free(text);
#elif defined(__linux__) || defined(__unix__)
    g_free(text);
#endif
}

static int set_clipboard_text(const char *text) {
#ifdef _WIN32
    wchar_t *wide = utf8_to_wide_dup(text);
    if (!wide) return 0;
    size_t length = wcslen(wide);
    size_t extra = 0;
    for (size_t i = 0; i < length; i++) {
        if (wide[i] == L'\n' && (!i || wide[i - 1] != L'\r')) extra++;
    }
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (length + extra + 1) * sizeof(*wide));
    wchar_t *buffer = memory ? GlobalLock(memory) : NULL;
    if (!buffer) {
        if (memory) GlobalFree(memory);
        free(wide);
        return 0;
    }
    for (size_t i = 0; i < length; i++) {
        if (wide[i] == L'\n' && (!i || wide[i - 1] != L'\r')) *buffer++ = L'\r';
        *buffer++ = wide[i];
    }
    *buffer = L'\0';
    GlobalUnlock(memory);
    free(wide);

    int copied = 0;
    HWND owner = (HWND)uiControlHandle(uiControl(g_gui.window));
    if (OpenClipboard(owner)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != NULL;
        CloseClipboard();
    }
    if (!copied) GlobalFree(memory);
    return copied;
#elif defined(__APPLE__)
    FILE *clipboard = popen("/usr/bin/pbcopy", "w");
    if (!clipboard) return 0;
    int written = fputs(text, clipboard) != EOF;
    return pclose(clipboard) == 0 && written;
#elif defined(__linux__) || defined(__unix__)
    GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(clipboard, text, -1);
    gtk_clipboard_set_can_store(clipboard, NULL, 0);
    gtk_clipboard_store(clipboard);
    return 1;
#else
    (void)text;
    return 0;
#endif
}

typedef struct {
    char **items;
    size_t count;
} UrlList;

static int url_list_contains(const UrlList *list, const char *url) {
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], url) == 0) return 1;
    }
    return 0;
}

/* The list borrows the trimmed lines from text, which must outlive it. */
static int collect_http_urls(char *text, UrlList *list) {
    if (!text || !*text) return 1;
    CURLU *parsed = curl_url();
    if (!parsed) return 0;
    size_t capacity = 0;
    int ok = 1;

    for (char *line = text; line && *line;) {
        char *next = strpbrk(line, "\r\n");
        if (next) *next++ = '\0';
        char *url = line;
        line = next;
        while (line && (*line == '\r' || *line == '\n')) line++;
        while (isspace((unsigned char)*url)) url++;
        char *end = url + strlen(url);
        while (end > url && isspace((unsigned char)end[-1])) *--end = '\0';

        /* Keep the address intact. Existing HTTP handlers expect a lowercase scheme. */
        size_t letters = strcspn(url, ":");
        if ((letters != 4 && letters != 5) || strncmp(url + letters, "://", 3) != 0) continue;
        for (size_t i = 0; i < letters; i++) url[i] = (char)tolower((unsigned char)url[i]);
        if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) continue;
        if (curl_url_set(parsed, CURLUPART_URL, url, 0) != CURLUE_OK || url_list_contains(list, url)) continue;

        if (list->count == capacity) {
            size_t grown_capacity = capacity ? capacity * 2 : 8;
            char **grown = realloc(list->items, grown_capacity * sizeof(*grown));
            if (!grown) {
                ok = 0;
                break;
            }
            list->items = grown;
            capacity = grown_capacity;
        }
        list->items[list->count++] = url;
    }
    curl_url_cleanup(parsed);
    return ok;
}

static void paste_clipboard_url_if_empty(void) {
    char *draft = uiEntryText(g_gui.url_entry);
    int empty = draft && !*draft;
    if (draft) uiFreeText(draft);
    if (!empty) return;

    char *text = get_clipboard_text();
    UrlList urls = {0};
    if (collect_http_urls(text, &urls) && urls.count)
        uiEntrySetText(g_gui.url_entry, urls.items[0]);
    free(urls.items);
    free_clipboard_text(text);
}

static void on_clipboard_window_focus_changed(uiWindow *w, void *data) {
    (void)data;
    if (uiWindowFocused(w) && !g_gui.shutdown_requested) paste_clipboard_url_if_empty();
}

#ifdef _WIN32
static LRESULT CALLBACK clipboard_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                                              UINT_PTR id, DWORD_PTR data) {
    (void)data;
    if (message == WM_CLIPBOARDUPDATE && !g_gui.shutdown_requested && uiWindowFocused(g_gui.window)) {
        paste_clipboard_url_if_empty();
    } else if (message == WM_NCDESTROY) {
        RemoveClipboardFormatListener(hwnd);
        RemoveWindowSubclass(hwnd, clipboard_window_proc, id);
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}
#endif

/* ------------------------------------------------------------------ */
/* uiQueueMain helpers                                                  */
/* ------------------------------------------------------------------ */

enum { LOG_TIME_COL, LOG_LEVEL_COL, LOG_MESSAGE_COL, LOG_COLOR_COL, LOG_BACKGROUND_COL, LOG_COLUMN_COUNT };
#define ACTIVITY_LOG_CAPACITY 1000

typedef struct { time_t when; LogLevel level; char msg[1024]; } ActivityEntry;
typedef struct LogPkt { ActivityEntry entry; struct LogPkt *next; } LogPkt;

static ActivityEntry activity_entries[ACTIVITY_LOG_CAPACITY];
static int activity_first, activity_count;
static LogPkt *activity_pending, *activity_tail;
static atomic_flag activity_lock = ATOMIC_FLAG_INIT;
static int activity_accepting;

static const char *activity_level_label(LogLevel level) {
    switch (level) {
        case LOG_SUCCESS: return "Success";
        case LOG_WARNING: return "Warning";
        case LOG_ERROR: return "Error";
        case LOG_DEBUG: return "Debug";
        case LOG_FAIL: return "Fail";
        default: return "Info";
    }
}

static int activity_num_columns(uiTableModelHandler *handler, uiTableModel *model) {
    (void)handler; (void)model;
    return LOG_COLUMN_COUNT;
}

static uiTableValueType activity_column_type(uiTableModelHandler *handler, uiTableModel *model, int column) {
    (void)handler; (void)model;
    return column == LOG_COLOR_COL || column == LOG_BACKGROUND_COL ? uiTableValueTypeColor : uiTableValueTypeString;
}

static int activity_num_rows(uiTableModelHandler *handler, uiTableModel *model) {
    (void)handler; (void)model;
    return activity_count;
}

static uiTableValue *activity_cell(uiTableModelHandler *handler, uiTableModel *model, int row, int column) {
    (void)handler; (void)model;
    const ActivityEntry *entry = &activity_entries[(activity_first + row) % ACTIVITY_LOG_CAPACITY];
    switch (column) {
        case LOG_TIME_COL: {
            char stamp[9] = "";
            struct tm *local = localtime(&entry->when);
            if (local) strftime(stamp, sizeof(stamp), "%H:%M:%S", local);
            return uiNewTableValueString(stamp);
        }
        case LOG_LEVEL_COL:
            return uiNewTableValueString(activity_level_label(entry->level));
        case LOG_MESSAGE_COL:
            return uiNewTableValueString(entry->msg);
        case LOG_COLOR_COL:
        case LOG_BACKGROUND_COL:
#ifdef _WIN32
            {
                HIGHCONTRASTW settings = { .cbSize = sizeof(settings) };
                if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
                    (settings.dwFlags & HCF_HIGHCONTRASTON)) return NULL;
            }
#endif
            if (column == LOG_BACKGROUND_COL) {
                switch (entry->level) {
                    case LOG_SUCCESS: return uiNewTableValueColor(0.89, 0.97, 0.92, 1);
                    case LOG_WARNING: return uiNewTableValueColor(1, 0.94, 0.81, 1);
                    case LOG_ERROR:
                    case LOG_FAIL: return uiNewTableValueColor(1, 0.90, 0.91, 1);
                    case LOG_DEBUG: return uiNewTableValueColor(0.94, 0.94, 0.94, 1);
                    default: return uiNewTableValueColor(0.91, 0.95, 1, 1);
                }
            }
            if (entry->level == LOG_WARNING) return uiNewTableValueColor(0.56, 0.31, 0.02, 1);
            if (entry->level == LOG_ERROR || entry->level == LOG_FAIL)
                return uiNewTableValueColor(0.70, 0.12, 0.16, 1);
            return NULL;
    }
    return NULL;
}

static void activity_set_cell(uiTableModelHandler *handler, uiTableModel *model,
                              int row, int column, const uiTableValue *value) {
    (void)handler; (void)model; (void)row; (void)column; (void)value;
}

static uiTableModelHandler activity_handler = {
    activity_num_columns, activity_column_type, activity_num_rows, activity_cell, activity_set_cell
};

static void activity_show_latest(void) {
#ifdef _WIN32
    if (activity_count && uiControlVisible(uiControl(g_gui.log_table))) {
        HWND hwnd = (HWND)uiControlHandle(uiControl(g_gui.log_table));
        ListView_EnsureVisible(hwnd, activity_count - 1, FALSE);
    }
#endif
}

static void on_activity_selection_changed(uiTable *table, void *data) {
    (void)data;
    if (g_gui.shutdown_requested) return;
    uiTableSelection *selection = uiTableGetSelection(table);
    int count = selection->NumRows;
    uiFreeTableSelection(selection);
    uiButtonSetText(g_gui.log_copy, count > 1 ? "Copy Messages" : "Copy Message");
    if (count) uiControlEnable(uiControl(g_gui.log_copy));
    else uiControlDisable(uiControl(g_gui.log_copy));
}

static void on_activity_copy(uiButton *button, void *data) {
    (void)data;
    uiTableSelection *selection = uiTableGetSelection(g_gui.log_table);
    size_t capacity = 1;
    for (int i = 0; i < selection->NumRows; i++) {
        int row = selection->Rows[i];
        if (row >= 0 && row < activity_count)
            capacity += strlen(activity_entries[(activity_first + row) % ACTIVITY_LOG_CAPACITY].msg) + 1;
    }
    char *text = capacity > 1 ? malloc(capacity) : NULL;
    if (text) {
        size_t length = 0;
        int copied_rows = 0;
        for (int i = 0; i < selection->NumRows; i++) {
            int row = selection->Rows[i];
            if (row < 0 || row >= activity_count) continue;
            const char *message = activity_entries[(activity_first + row) % ACTIVITY_LOG_CAPACITY].msg;
            if (copied_rows++) text[length++] = '\n';
            size_t size = strlen(message);
            memcpy(text + length, message, size);
            length += size;
        }
        text[length] = '\0';
    }
    uiFreeTableSelection(selection);
    if (capacity == 1) return;
    if (text && set_clipboard_text(text)) uiButtonSetText(button, "Copied");
    else uiMsgBoxError(g_gui.window, "Could not copy messages", "Please try again.");
    free(text);
}

static void on_activity_toggle(uiButton *button, void *data) {
    (void)data;
    if (uiControlVisible(uiControl(g_gui.log_table))) {
        uiControlHide(uiControl(g_gui.log_table));
        uiControlHide(uiControl(g_gui.log_copy));
        uiButtonSetText(button, "Show Activity Log");
#ifdef _WIN32
        set_toolbar_button_icon(button, ICON_ADD);
#endif
    } else {
        uiControlShow(uiControl(g_gui.log_table));
        uiControlShow(uiControl(g_gui.log_copy));
        on_activity_selection_changed(g_gui.log_table, NULL);
        uiButtonSetText(button, "Hide Activity Log");
#ifdef _WIN32
        set_toolbar_button_icon(button, ICON_MINUS);
#endif
        activity_show_latest();
    }
}

static LogPkt *take_activity_packets(int stop) {
    while (atomic_flag_test_and_set(&activity_lock)) {}
    if (stop) activity_accepting = 0;
    LogPkt *pkt = activity_pending;
    activity_pending = activity_tail = NULL;
    atomic_flag_clear(&activity_lock);
    return pkt;
}

static void log_on_main(void *data) {
    (void)data;
    LogPkt *pkt = take_activity_packets(0);
    while (pkt) {
        if (activity_count == ACTIVITY_LOG_CAPACITY) {
            activity_first = (activity_first + 1) % ACTIVITY_LOG_CAPACITY;
            activity_count--;
            uiTableModelRowDeleted(g_gui.log_model, 0);
        }
        activity_entries[(activity_first + activity_count) % ACTIVITY_LOG_CAPACITY] = pkt->entry;
        uiTableModelRowInserted(g_gui.log_model, activity_count++);
        LogPkt *next = pkt->next;
        free(pkt);
        pkt = next;
    }
    if (g_gui.log_table && !g_gui.shutdown_requested) activity_show_latest();
}

void gui_log(LogLevel level, const char *fmt, ...) {
    LogPkt *pkt = (LogPkt *)malloc(sizeof(LogPkt));
    if (!pkt) return;
    pkt->entry.level = level;
    pkt->entry.when = time(NULL);
    pkt->next = NULL;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pkt->entry.msg, sizeof(pkt->entry.msg), fmt, ap);
    va_end(ap);
    pkt->entry.msg[sizeof(pkt->entry.msg) - 1] = '\0';
#ifdef DEBUG
    // Also log to stderr for crash diagnosis
    fprintf(stderr, "[gui_log][%d] %s\n", (int)level, pkt->entry.msg);
    fflush(stderr);
#endif

    /* Build the prefix for the log file */
    const char *prefix;
    switch (level) {
        case LOG_SUCCESS: prefix = "[SUCCESS] "; break;
        case LOG_WARNING: prefix = "[WARNING] "; break;
        case LOG_ERROR:   prefix = "[ERROR]  "; break;
        case LOG_DEBUG:   prefix = "[DEBUG]  "; break;
        case LOG_FAIL:    prefix = "[FAIL]   "; break;
        default:          prefix = "[INFO] "; break;
    }

    /* Always persist to ludo.log; additionally mirror to the on-screen log */
    dm_log("%s%s", prefix, pkt->entry.msg);
    while (atomic_flag_test_and_set(&activity_lock)) {}
    int accepting = activity_accepting;
    int schedule = accepting && !activity_pending;
    if (accepting) {
        if (activity_tail) activity_tail->next = pkt;
        else activity_pending = pkt;
        activity_tail = pkt;
    }
    atomic_flag_clear(&activity_lock);
    if (schedule) uiQueueMain(log_on_main, NULL);
    if (!accepting) free(pkt);
}

static void append_multiline_text(uiMultilineEntry *entry, const char *text, int newline) {
    if (!entry || !text) return;
    uiMultilineEntryAppend(entry, text);
    if (newline) uiMultilineEntryAppend(entry, "\n");
}

static int read_text_file_utf8(const char *path, char **out_text) {
    FILE *f;
    char *buf = NULL;
    long size;
    size_t read_bytes;

    if (!out_text) return 0;
    *out_text = NULL;

    f = fopen_utf8(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }
    size = ftell(f);
    if (size < 0) {
        fclose(f);
        return 0;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }

    buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return 0;
    }
    read_bytes = (size > 0) ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (size > 0 && read_bytes != (size_t)size) {
        free(buf);
        return 0;
    }
    buf[size] = '\0';

    if ((size_t)size >= 3 &&
        (unsigned char)buf[0] == 0xEF &&
        (unsigned char)buf[1] == 0xBB &&
        (unsigned char)buf[2] == 0xBF) {
        memmove(buf, buf + 3, (size_t)size - 2);
    }

    *out_text = buf;
    return 1;
}

static void trim_snippet_name(const char *filename, char *out, size_t out_sz) {
    size_t len = strlen(filename);

    if (len > 4 && strcmp(filename + len - 4, ".lua") == 0) {
        len -= 4;
    }
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, filename, len);
    out[len] = '\0';
}

static int append_snippet_entry(LuaTestCtx *ctx, const char *filename, const char *path) {
    SnippetEntry *tmp;

    tmp = (SnippetEntry *)realloc(ctx->snippets, (size_t)(ctx->snippet_count + 1) * sizeof(*tmp));
    if (!tmp) return 0;

    ctx->snippets = tmp;
    trim_snippet_name(filename, ctx->snippets[ctx->snippet_count].name,
                      sizeof(ctx->snippets[ctx->snippet_count].name));
    strncpy(ctx->snippets[ctx->snippet_count].path, path,
            sizeof(ctx->snippets[ctx->snippet_count].path) - 1);
    ctx->snippets[ctx->snippet_count].path[sizeof(ctx->snippets[ctx->snippet_count].path) - 1] = '\0';
    ctx->snippet_count++;
    return 1;
}

static int compare_snippets(const void *a, const void *b) {
    const SnippetEntry *sa = (const SnippetEntry *)a;
    const SnippetEntry *sb = (const SnippetEntry *)b;
    return strcmp(sa->name, sb->name);
}

static void load_snippets_from_dir(LuaTestCtx *ctx, const char *dir_path) {
#ifdef _WIN32
    wchar_t pattern[1024];
    wchar_t *dir_w = utf8_to_wide_dup(dir_path);
    WIN32_FIND_DATAW fd;
    HANDLE hfind;

    if (!dir_w) return;
    if (_snwprintf(pattern, sizeof(pattern) / sizeof(pattern[0]), L"%ls\\*.lua", dir_w) < 0) {
        free(dir_w);
        return;
    }

    hfind = FindFirstFileW(pattern, &fd);
    if (hfind == INVALID_HANDLE_VALUE) {
        free(dir_w);
        return;
    }
    do {
        char filename_utf8[256];
        char full_path_utf8[1024];
        wchar_t full_path[1024];

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_snwprintf(full_path, sizeof(full_path) / sizeof(full_path[0]), L"%ls\\%ls", dir_w, fd.cFileName) < 0) {
            continue;
        }
        if (!wide_to_utf8(fd.cFileName, filename_utf8, sizeof(filename_utf8))) continue;
        if (!wide_to_utf8(full_path, full_path_utf8, sizeof(full_path_utf8))) continue;
        if (!append_snippet_entry(ctx, filename_utf8, full_path_utf8)) break;
    } while (FindNextFileW(hfind, &fd));
    FindClose(hfind);
    free(dir_w);
#else
    DIR *dir = opendir(dir_path);
    struct dirent *ent;

    if (!dir) return;
    while ((ent = readdir(dir)) != NULL) {
        size_t name_len = strlen(ent->d_name);
        char full_path[1024];

        if (name_len < 5) continue;
        if (strcmp(ent->d_name + name_len - 4, ".lua") != 0) continue;
        snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, ent->d_name);
        full_path[sizeof(full_path) - 1] = '\0';
        if (!append_snippet_entry(ctx, ent->d_name, full_path)) break;
    }
    closedir(dir);
#endif

    if (ctx->snippet_count > 1) {
        qsort(ctx->snippets, (size_t)ctx->snippet_count, sizeof(ctx->snippets[0]), compare_snippets);
    }
}

static int snippet_model_num_columns(uiTableModelHandler *mh, uiTableModel *m) {
    (void)mh;
    (void)m;
    return 1;
}

static uiTableValueType snippet_model_column_type(uiTableModelHandler *mh, uiTableModel *m, int column) {
    (void)mh;
    (void)m;
    (void)column;
    return uiTableValueTypeString;
}

static int snippet_model_num_rows(uiTableModelHandler *mh, uiTableModel *m) {
    SnippetTableModel *model = (SnippetTableModel *)mh;
    (void)m;
    return (model && model->ctx) ? model->ctx->snippet_count : 0;
}

static uiTableValue *snippet_model_cell_value(uiTableModelHandler *mh, uiTableModel *m, int row, int column) {
    SnippetTableModel *model = (SnippetTableModel *)mh;
    (void)m;
    (void)column;
    if (!model || !model->ctx || row < 0 || row >= model->ctx->snippet_count) {
        return uiNewTableValueString("");
    }
    return uiNewTableValueString(model->ctx->snippets[row].name);
}

static void snippet_model_set_cell_value(uiTableModelHandler *mh, uiTableModel *m,
                                         int row, int column, const uiTableValue *val) {
    (void)mh;
    (void)m;
    (void)row;
    (void)column;
    (void)val;
}

static void load_snippet_into_editor(LuaTestCtx *ctx, int row) {
    char *snippet_text = NULL;

    if (!ctx || row < 0 || row >= ctx->snippet_count) return;
    if (!read_text_file_utf8(ctx->snippets[row].path, &snippet_text)) {
        gui_log(LOG_ERROR, "Failed to load snippet: %s", ctx->snippets[row].path);
        return;
    }

    uiMultilineEntrySetText(ctx->script_entry, snippet_text);
    free(snippet_text);
}

static void on_snippet_row_double_clicked(uiTable *t, int row, void *data) {
    LuaTestCtx *ctx = (LuaTestCtx *)data;
    (void)t;
    load_snippet_into_editor(ctx, row);
}

typedef struct LuaTesterRun {
    LudoTesterBindings bindings;
    struct LuaTesterRun *previous;
} LuaTesterRun;

/* Active executions can nest when a script pumps the UI event loop. */
static LuaTesterRun *active_lua_tester_run;

static int destroy_http_test_window(uiWindow *w, void *data) {
    HttpTestCtx *ctx = (HttpTestCtx *)data;

    persist_http_test_window_state(w);
    if (g_active_http_test_ctx == ctx) {
        g_active_http_test_ctx = NULL;
    }
    if (ctx) {
        for (LuaTesterRun *run = active_lua_tester_run; run; run = run->previous) {
            if (run->bindings.http_response_content == ctx->output_entry) {
                run->bindings.http_response_content = NULL;
                run->bindings.http_response_header = NULL;
            }
        }
    }
    uiControlDestroy(uiControl(w));
    free(ctx);
    return 0;
}

static int destroy_lua_test_window(uiWindow *w, void *data) {
    LuaTestCtx *ctx = (LuaTestCtx *)data;

    if (data && g_active_lua_test_ctx == (LuaTestCtx *)data)
        g_active_lua_test_ctx = NULL;
    if (ctx) {
        persist_lua_test_window_state(ctx);
        for (LuaTesterRun *run = active_lua_tester_run; run; run = run->previous) {
            if (run->bindings.lua_output == ctx->output_entry)
                run->bindings.lua_output = NULL;
        }
    }
    uiControlDestroy(uiControl(w));
    if (ctx) {
        free(ctx->snippets);
        if (ctx->snippet_model) {
            uiFreeTableModel(ctx->snippet_model);
        }
        free(ctx);
    }
    return 0;
}

/* Static callbacks for test windows (must be file-level, not nested) */
static void http_test_on_send(uiButton *b, void *ud) {
    (void)b;
    HttpTestCtx *ctx = (HttpTestCtx *)ud;
    if (!ctx) return;
    const char *url = uiEntryText(ctx->url_entry);
    const char *headers = uiMultilineEntryText(ctx->header_entry);

    HttpRawResult result;
    int rc = http_raw_get(url ? url : "", headers, &result);

    if (rc != 0) {
        gui_log(LOG_ERROR, "[HTTP DEBUG] %s", result.error);
        uiMultilineEntrySetText(ctx->output_entry, result.error);
        uiMultilineEntrySetText(ctx->header_resp_entry, "");
        http_raw_result_free(&result);
        if (url) uiFreeText((char *)url);
        if (headers) uiFreeText((char *)headers);
        return;
    }

    uiMultilineEntrySetText(ctx->header_resp_entry,
                            result.resp_headers ? result.resp_headers : "");

    const char *status_fmt = "[HTTP %ld]\n";
    char status_hdr[64];
    int hdr_len = snprintf(status_hdr, sizeof(status_hdr), status_fmt, result.status_code);
    if (hdr_len < 0) hdr_len = 0;

    size_t out_len = (size_t)hdr_len + (result.body_len ? result.body_len : 0);
    char *out = (char *)malloc(out_len + 1);
    if (out) {
        if (hdr_len > 0) memcpy(out, status_hdr, (size_t)hdr_len);
        if (result.body && result.body_len > 0)
            memcpy(out + hdr_len, result.body, result.body_len);
        out[out_len] = '\0';
        uiMultilineEntrySetText(ctx->output_entry, out);
        free(out);
    } else {
        uiMultilineEntrySetText(ctx->output_entry, status_hdr);
    }

    http_raw_result_free(&result);
    if (url) uiFreeText((char *)url);
    if (headers) uiFreeText((char *)headers);
}

static int lua_test_result_string(lua_State *L) {
    luaL_tolstring(L, 1, NULL);
    return 1;
}

static void lua_test_on_exec(uiButton *b, void *ud) {
    (void)b;
    LuaTestCtx *ctx = (LuaTestCtx *)ud;
    if (!ctx) return;
    const char *script = uiMultilineEntryText(ctx->script_entry);
    if (!script) return;

    lua_State *L = luaL_newstate();
    if (!L) {
        gui_log(LOG_ERROR, "[LUA DEBUG] luaL_newstate failed");
        uiFreeText((char*)script);
        return;
    }
    luaL_openlibs(L);
    http_module_register(L);
    ludo_module_register(L);
    LuaTesterRun run = {0};
    run.bindings.lua_output = ctx->output_entry;
    if (g_active_http_test_ctx) {
        run.bindings.http_response_content = g_active_http_test_ctx->output_entry;
        run.bindings.http_response_header = g_active_http_test_ctx->header_resp_entry;
    }
    run.previous = active_lua_tester_run;
    active_lua_tester_run = &run;
    ludo_module_set_tester_bindings(L, &run.bindings);
    luaL_requiref(L, "ui", luaopen_libuilua, 1);
    lua_pop(L, 1);

    uiMultilineEntrySetText(ctx->output_entry, "");

    int res = luaL_loadstring(L, script);
    if (res == LUA_OK) res = lua_pcall(L, 0, LUA_MULTRET, 0);
    if (res != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        gui_log(LOG_ERROR, "%s", err ? err : "(nil)");
        if (run.bindings.lua_output)
            append_multiline_text(run.bindings.lua_output, err ? err : "Lua error", 1);
        goto done;
    }
    if (!run.bindings.lua_output) goto done;

    int nret = lua_gettop(L);
    char buf[8192] = {0};
    size_t offset = 0;

    for (int i = 1; i <= nret && offset < sizeof(buf) - 1; i++) {
        const char *s = lua_tolstring(L, i, NULL);
        int temporary = s == NULL;
        if (temporary) {
            lua_pushcfunction(L, lua_test_result_string);
            lua_pushvalue(L, i);
            if (lua_pcall(L, 1, 1, 0) == LUA_OK)
                s = lua_tostring(L, -1);
        }
        if (s) {
            int written = snprintf(buf + offset, sizeof(buf) - offset, "%s%s",
                                   s, (i < nret) ? "\t" : "");
            if (written > 0) offset += (size_t)written;
        }
        if (temporary) lua_pop(L, 1);
    }
    uiMultilineEntry *output = run.bindings.lua_output;
    if (!output) goto done;
    if (buf[0]) {
        char *existing = uiMultilineEntryText(output);
        int needs_newline = existing && existing[0] != '\0';
        if (existing) uiFreeText(existing);
        if (needs_newline) append_multiline_text(output, "", 1);
        append_multiline_text(output, buf, 1);
    } else {
        char *existing = uiMultilineEntryText(output);
        int has_output = existing && existing[0] != '\0';
        if (existing) uiFreeText(existing);
        if (!has_output) {
            uiMultilineEntrySetText(output, "Execution finished (no output).");
        }
    }
done:
    lua_engine_close_state(L);
    active_lua_tester_run = run.previous;
    uiFreeText((char*)script);
}

/* ------------------------------------------------------------------ */
/* Download row management (main thread only)                          */
/* ------------------------------------------------------------------ */

static DownloadRow *find_row(int id) {
    for (int i = 0; i < g_gui.row_count; i++) {
        if (g_gui.rows[i].status.id == id) return &g_gui.rows[i];
    }
    return NULL;
}

static int find_row_index(int id) {
    for (int i = 0; i < g_gui.row_count; i++) {
        if (g_gui.rows[i].status.id == id) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Downloads table model handlers                                      */
/* ------------------------------------------------------------------ */
static int downloads_modelNumColumns(uiTableModelHandler *mh, uiTableModel *m) {
    (void)mh; (void)m; return 9;
}

static uiTableValueType downloads_modelColumnType(uiTableModelHandler *mh, uiTableModel *m, int column) {
    (void)mh; (void)m;
    switch (column) {
        case 0: return uiTableValueTypeInt;    /* checkbox */
        case 1: return uiTableValueTypeString; /* Name */
        case 2: return uiTableValueTypeString; /* Size */
        case 3: return uiTableValueTypeString; /* Status */
        case 4: return uiTableValueTypeString; /* Started */
        case 5: return uiTableValueTypeString; /* Speed */
        case 6: return uiTableValueTypeInt;    /* Progress */
        case 7: return uiTableValueTypeString; /* Button Text */
        case 8: return uiTableValueTypeInt;    /* Button Clickable Boolean */
    }
    return uiTableValueTypeString;
}

static int downloads_modelNumRows(uiTableModelHandler *mh, uiTableModel *m) {
    (void)mh; (void)m;
    return g_gui.row_count;
}

static uiTableValue *downloads_modelCellValue(uiTableModelHandler *mh, uiTableModel *m, int row, int column) {
    (void)mh; (void)m;
    if (row < 0 || row >= g_gui.row_count) return NULL;
    DownloadRow *r = &g_gui.rows[row];
    char buf[128];
    time_t now = time(NULL);
    switch (column) {
        case 0: return uiNewTableValueInt(r->selected);
        case 1: return uiNewTableValueString(r->status.filename[0] ? r->status.filename : "");
        case 2: {
            if (r->status.state == DOWNLOAD_STATE_COMPLETED && r->status.total_bytes > 0) {
                /* Format strictly as a single size */
                if (r->status.total_bytes >= (1LL<<30))
                    snprintf(buf, sizeof(buf), "%.2f GB", r->status.total_bytes/1024.0/1024.0/1024.0);
                else if (r->status.total_bytes >= (1LL<<20))
                    snprintf(buf, sizeof(buf), "%.2f MB", r->status.total_bytes/1024.0/1024.0);
                else
                    snprintf(buf, sizeof(buf), "%lld B", (long long)r->status.total_bytes);
            } else if (r->status.total_bytes > 0) {
                /* Active: Show Downloaded / Total */
                double dl = (double)r->status.downloaded_bytes, tot = (double)r->status.total_bytes;
                if (tot >= (1LL<<30))
                    snprintf(buf, sizeof(buf), "%.2f / %.2f GB", dl/1073741824.0, tot/1073741824.0);
                else if (tot >= (1LL<<20))
                    snprintf(buf, sizeof(buf), "%.2f / %.2f MB", dl/1048576.0, tot/1048576.0);
                else
                    snprintf(buf, sizeof(buf), "%lld / %lld B",
                             (long long)r->status.downloaded_bytes,
                             (long long)r->status.total_bytes);
            } else if (r->status.downloaded_bytes > 0) {
                if (r->status.downloaded_bytes >= (1LL<<20))
                    snprintf(buf, sizeof(buf), "%.2f MB", r->status.downloaded_bytes/1048576.0);
                else
                    snprintf(buf, sizeof(buf), "%lld B", (long long)r->status.downloaded_bytes);
            } else {
                snprintf(buf, sizeof(buf), "-");
            }
            return uiNewTableValueString(buf);
        }
        case 3: {
            /* Status string */
            const char *st = "?";
            switch (r->status.state) {
                case DOWNLOAD_STATE_QUEUED: st = "Queued"; break;
                case DOWNLOAD_STATE_RUNNING: st = "Running"; break;
                case DOWNLOAD_STATE_PAUSED: st = "Paused"; break;
                case DOWNLOAD_STATE_COMPLETED: st = "Completed"; break;
                case DOWNLOAD_STATE_FAILED: st = "Failed"; break;
                default: st = "Unknown"; break;
            }
            return uiNewTableValueString(st);
        }
        case 4: {
            if (r->status.start_time) {
                struct tm *t = localtime(&r->status.start_time);
                // if less than 24 hours, show HH:MM:SS, else show date
                if (now - r->status.start_time >= 24*3600) {
                    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", t->tm_year + 1900, t->tm_mon + 1, t->tm_mday);
                } else {
                    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", t->tm_hour, t->tm_min, t->tm_sec);
                }
            } else snprintf(buf, sizeof(buf), "-");
            return uiNewTableValueString(buf);
        }
        case 5: {
            if (r->status.speed_bps > 0.0) {
                if (r->status.speed_bps >= 1024.0*1024.0) snprintf(buf, sizeof(buf), "%.2f MB/s", r->status.speed_bps/1024.0/1024.0);
                else if (r->status.speed_bps >= 1024.0) snprintf(buf, sizeof(buf), "%.2f KB/s", r->status.speed_bps/1024.0);
                else snprintf(buf, sizeof(buf), "%.0f B/s", r->status.speed_bps);
            } else snprintf(buf, sizeof(buf), "-");
            return uiNewTableValueString(buf);
        }
        case 6: {
            int pct = (int)r->status.progress;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            return uiNewTableValueInt(pct);
        }
        case 7: {
            /* Button text based on state */
            const char *btn = "⚙";
            switch (r->status.state) {
                case DOWNLOAD_STATE_COMPLETED: 
                case DOWNLOAD_STATE_FAILED:    btn = "❌"; break; /* Remove */
                case DOWNLOAD_STATE_QUEUED: 
                case DOWNLOAD_STATE_RUNNING:   btn = "⏸"; break; /* Pause */
                case DOWNLOAD_STATE_PAUSED:    btn = "▶"; break;  /* Resume */
            }
            return uiNewTableValueString(btn);
        }
        case 8: {
            /* Button clickability. 1 = enabled, 0 = disabled */
            return uiNewTableValueInt(1);
        }
    }
    return NULL;
}

static void downloads_modelSetCellValue(uiTableModelHandler *mh, uiTableModel *m, int row, int column, const uiTableValue *val) {
    (void)mh; (void)m;
    if (row < 0 || row >= g_gui.row_count) return;
    DownloadRow *r = &g_gui.rows[row];
    if (column == 0) {
        r->selected = uiTableValueInt(val);
        if (g_downloads_model) uiTableModelRowChanged(g_downloads_model, row);
    }
    /* NEW: Handle the inline button click */
    else if (column == 7) {
        int target_id = r->status.id; /* BEST PRACTICE: Store before shifting the array! */
        
        /* Determine action based on state */
        if (r->status.state == DOWNLOAD_STATE_COMPLETED || r->status.state == DOWNLOAD_STATE_FAILED) {
            /* Remove the download.  download_manager_remove dispatches a final
             * marked_for_removal progress update; gui_on_progress deletes the row. */
            download_manager_remove(target_id);
            gui_log(LOG_INFO, "Scheduled removal of download id=%d via inline button", target_id);
        } else if (r->status.state == DOWNLOAD_STATE_QUEUED || r->status.state == DOWNLOAD_STATE_RUNNING) {
            download_manager_pause(target_id);
        } else if (r->status.state == DOWNLOAD_STATE_PAUSED) {
            download_manager_resume(target_id);
        }
    }
}

/* Select latest active download for pause/resume/remove actions. */
/*static int pick_target_download_id(void) {
    if (g_gui.active_download_id > 0) {
        return g_gui.active_download_id;
    }

    // BEST PRACTICE: Iterate the local GUI state, not the shared backend list
    for (int i = 0; i < g_gui.row_count; i++) {
        DownloadState state = g_gui.rows[i].state;
        if (state == DOWNLOAD_STATE_RUNNING || state == DOWNLOAD_STATE_QUEUED || state == DOWNLOAD_STATE_PAUSED) {
            return g_gui.rows[i].download_id;
        }
    }
    
    // Fallback to the first row if nothing active
    if (g_gui.row_count > 0) return g_gui.rows[0].download_id;
    return -1;
}*/

#ifdef _WIN32
static void set_main_window_icon(void) {
    HWND hwnd = (HWND)uiControlHandle(uiControl(g_gui.window));
    if (!hwnd) return;

    HINSTANCE hinst = GetModuleHandle(NULL);
    HICON hicon = (HICON)LoadImage(hinst, MAKEINTRESOURCE(IDI_APP_ICON),
                                   IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    int from_file = 0;

    if (!hicon) {
        const char *candidates[] = {
            "res/icon/ludo.ico",
            "../res/icon/ludo.ico",
            "../../res/icon/ludo.ico"
        };
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
            wchar_t *candidate_w = utf8_to_wide_dup(candidates[i]);
            if (!candidate_w) continue;
            hicon = (HICON)LoadImageW(NULL, candidate_w, IMAGE_ICON, 0, 0,
                                      LR_LOADFROMFILE | LR_DEFAULTSIZE);
            free(candidate_w);
            if (hicon) {
                from_file = 1;
                break;
            }
        }
    }

    if (!hicon) return;

    SendMessage(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hicon);
    SendMessage(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hicon);
    g_gui.app_icon = hicon;
    g_gui.app_icon_from_file = from_file;
}

static int resolve_toolbar_png_path(const char *name, char *out, size_t out_sz) {
    const char *candidates[] = {
        "res/toolbars/32",
        "../res/toolbars/32",
        "../../res/toolbars/32"
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        snprintf(out, out_sz, "%s/%s", candidates[i], name);
        FILE *f = fopen_utf8(out, "rb");
        if (f) {
            fclose(f);
            return 1;
        }
    }
    return 0;
}

static const uiWindowsButtonStyle primary_download_style = {
    RGB(28, 91, 186), RGB(255, 255, 255), RGB(22, 72, 147), 7
};

static void set_toolbar_button_icon(uiButton *button, const char *icon) {
    char path[1024];
    uiImage *image = resolve_toolbar_png_path(icon, path, sizeof(path))
        ? uiWindowsLoadImageFromFile(path, 18, 18, NULL) : NULL;
    uiWindowsButtonSetImage(button, image, uiWindowsButtonImageLeft);
    if (image) uiFreeImage(image);
}

static void style_toolbar_button(uiButton *button, const char *icon, const uiWindowsButtonStyle *style) {
    uiWindowsButtonSetStyle(button, style);
    set_toolbar_button_icon(button, icon);
}

static void paint_table_header_background(HDC dc, RECT rect, COLORREF color) {
    HBRUSH brush = (HBRUSH)GetStockObject(DC_BRUSH);
    COLORREF previous = SetDCBrushColor(dc, color);
    FillRect(dc, &rect, brush);
    rect.top = rect.bottom - 1;
    SetDCBrushColor(dc, RGB(175, 193, 219));
    FillRect(dc, &rect, brush);
    SetDCBrushColor(dc, previous);
}

static LRESULT draw_table_header(HWND header, NMCUSTOMDRAW *draw, HFONT bold) {
    const COLORREF background = RGB(221, 233, 249);
    if (draw->dwDrawStage == CDDS_PREPAINT) {
        HIGHCONTRASTW settings = { .cbSize = sizeof(settings) };
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
            (settings.dwFlags & HCF_HIGHCONTRASTON)) return CDRF_DODEFAULT;
        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    }
    if (draw->dwDrawStage == CDDS_POSTPAINT) {
        RECT trailing, cell;
        GetClientRect(header, &trailing);
        int count = Header_GetItemCount(header);
        int last = count > 0 ? Header_OrderToIndex(header, count - 1) : -1;
        if (last >= 0 && Header_GetItemRect(header, last, &cell) && cell.right > trailing.left)
            trailing.left = cell.right;
        if (trailing.left < trailing.right) paint_table_header_background(draw->hdc, trailing, background);
        return CDRF_DODEFAULT;
    }
    if (draw->dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;

    WCHAR title[256] = L"";
    HDITEMW item = { .mask = HDI_TEXT | HDI_FORMAT, .pszText = title, .cchTextMax = ARRAYSIZE(title) };
    if (!SendMessageW(header, HDM_GETITEMW, draw->dwItemSpec, (LPARAM)&item)) return CDRF_DODEFAULT;

    HDC dc = draw->hdc;
    int saved = SaveDC(dc);
    if (!saved) return CDRF_DODEFAULT;
    RECT rect = draw->rc;
    IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    COLORREF color = background;
    if (draw->uItemState & CDIS_SELECTED) color = RGB(190, 213, 244);
    else if (draw->uItemState & CDIS_HOT) color = RGB(207, 225, 249);
    paint_table_header_background(dc, rect, color);
    RECT divider = rect;
    divider.left = divider.right - 1;
    SetDCBrushColor(dc, RGB(175, 193, 219));
    FillRect(dc, &divider, (HBRUSH)GetStockObject(DC_BRUSH));

    int padding = MulDiv(7, GetDeviceCaps(dc, LOGPIXELSX), 96);
    rect.left += padding;
    rect.right -= padding;
    COLORREF foreground = RGB(36, 57, 87);
    if ((item.fmt & (HDF_SORTUP | HDF_SORTDOWN)) && rect.right - rect.left >= 10) {
        int x = rect.right - 4;
        int y = (rect.top + rect.bottom) / 2;
        int direction = (item.fmt & HDF_SORTUP) ? 1 : -1;
        POINT points[] = { {x - 4, y + 2 * direction}, {x + 4, y + 2 * direction}, {x, y - 3 * direction} };
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(NULL_PEN));
        SetDCBrushColor(dc, foreground);
        Polygon(dc, points, ARRAYSIZE(points));
        rect.right -= 11;
    }
    if (bold) SelectObject(dc, bold);
    SetTextColor(dc, foreground);
    SetBkMode(dc, TRANSPARENT);
    UINT align = DT_LEFT;
    if ((item.fmt & HDF_JUSTIFYMASK) == HDF_RIGHT) align = DT_RIGHT;
    else if ((item.fmt & HDF_JUSTIFYMASK) == HDF_CENTER) align = DT_CENTER;
    if (rect.right > rect.left)
        DrawTextW(dc, title, -1, &rect, align | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RestoreDC(dc, saved);
    return CDRF_SKIPDEFAULT;
}

static LRESULT CALLBACK table_header_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NOTIFY) {
        const NMHDR *notice = (const NMHDR *)lparam;
        if (notice->code == NM_CUSTOMDRAW && notice->hwndFrom == ListView_GetHeader(hwnd))
            return draw_table_header(notice->hwndFrom, (NMCUSTOMDRAW *)lparam, (HFONT)data);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, table_header_proc, id);
        if (data) DeleteObject((HFONT)data);
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

static void style_table_header(uiTable *table) {
    HWND hwnd = (HWND)uiControlHandle(uiControl(table));
    HWND header = ListView_GetHeader(hwnd);
    if (!header) return;

    HFONT base = (HFONT)SendMessageW(header, WM_GETFONT, 0, 0);
    if (!base) base = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
    HFONT bold = NULL;
    LOGFONTW font;
    if (base && GetObjectW(base, sizeof(font), &font)) {
        font.lfWeight = FW_BOLD;
        bold = CreateFontIndirectW(&font);
    }
    if (SetWindowSubclass(hwnd, table_header_proc, 0, (DWORD_PTR)bold))
        InvalidateRect(header, NULL, TRUE);
    else if (bold)
        DeleteObject(bold);
}

#endif

static DownloadRow *add_row(int id, const char *filename) {
    if (g_gui.row_count >= g_gui.row_capacity) {
        int new_cap = (g_gui.row_capacity > 0) ? g_gui.row_capacity * 2
                                              : DOWNLOAD_ROWS_INITIAL;
        DownloadRow *grown = (DownloadRow *)realloc(
            g_gui.rows, (size_t)new_cap * sizeof(DownloadRow));
        if (!grown) {
            gui_log(LOG_ERROR, "Out of memory growing the download table");
            return NULL;
        }
        g_gui.rows = grown;
        g_gui.row_capacity = new_cap;
    }

    DownloadRow *r = &g_gui.rows[g_gui.row_count];
    memset(r, 0, sizeof(*r));
    r->status.id = id;
    r->selected = 0;
    strncpy(r->status.filename, filename ? filename : "", sizeof(r->status.filename)-1);
    r->status.filename[sizeof(r->status.filename)-1] = '\0';
    r->status.state = DOWNLOAD_STATE_QUEUED;
    int idx = g_gui.row_count;
    g_gui.row_count++;
    if (g_downloads_model)
        uiTableModelRowInserted(g_downloads_model, idx);
    return r;
}

/* Free dialog context on user-initiated close. */
static int on_child_window_closing(uiWindow *w, void *data) {
    persist_add_urls_window_state(w);
    if (data && g_active_add_urls_ctx == (AddUrlsCtx *)data)
        g_active_add_urls_ctx = NULL;
    uiControlDestroy(uiControl(w));
    free(data);
    return 0;
}

static void on_add_urls_submit(uiButton *b, void *ud) {
    (void)b;
    AddUrlsCtx *ctx = (AddUrlsCtx *)ud;
    char *text = uiMultilineEntryText(ctx->urls_entry);
    UrlList urls = {0};
    int ok = collect_http_urls(text, &urls);
    if (ok) {
        for (size_t i = 0; i < urls.count; i++) {
            task_queue_push(&g_url_queue, urls.items[i]);
            gui_log(LOG_INFO, "Queued: %s", urls.items[i]);
        }
    }
    free(urls.items);
    if (text) uiFreeText(text);
    if (!ok) {
        uiMsgBoxError(ctx->win, "Could not read URLs", "Your draft is still open. Please try again.");
        return;
    }
    on_child_window_closing(ctx->win, ctx);
}

static void on_add_urls_cancel(uiButton *button, void *data) {
    (void)button;
    AddUrlsCtx *ctx = data;
    on_child_window_closing(ctx->win, ctx);
}

static void show_add_urls_window(void) {
    if (g_active_add_urls_ctx) {
        AddUrlsCtx *ctx = g_active_add_urls_ctx;
        uiControlShow(uiControl(ctx->win));
#ifdef _WIN32
        HWND hwnd = (HWND)uiControlHandle(uiControl(ctx->win));
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
#endif
        uiControlSetFocus(uiControl(ctx->urls_entry));
        return;
    }

    AddUrlsCtx *ctx = malloc(sizeof(AddUrlsCtx));
    if (!ctx) {
        gui_log(LOG_ERROR, "Failed to allocate Add URLs dialog context.");
        return;
    }
    int window_width = 700;
    int window_height = 400;

    gui_get_window_size(LUDO_GUI_WINDOW_ADD_URLS, 700, 400, &window_width, &window_height);
    uiWindow *win = uiNewWindow("Add Multiple URLs", window_width, window_height, 0);
    uiWindowSetMargined(win, 1);
#ifdef _WIN32
    uiWindowsWindowSetBackgroundColor(win, RGB(242, 246, 252));
#endif
    
    uiBox *vbox = uiNewVerticalBox();
    uiBoxSetPadded(vbox, 1);
    
    uiLabel *lbl = uiNewLabel("Enter URLs (one per line):");
#ifdef _WIN32
    uiWindowsLabelSetTextColor(lbl, RGB(40, 59, 91));
#endif
    uiBoxAppend(vbox, uiControl(lbl), 0);
    
    uiMultilineEntry *me = uiNewMultilineEntry();
    char *clipboard = get_clipboard_text();
    UrlList urls = {0};
    if (collect_http_urls(clipboard, &urls) && urls.count) {
        /* Compact the validated lines in place, keeping their clipboard order. */
        char *out = clipboard;
        for (size_t i = 0; i < urls.count; i++) {
            if (i) *out++ = '\n';
            size_t length = strlen(urls.items[i]);
            memmove(out, urls.items[i], length);
            out += length;
        }
        *out = '\0';
        uiMultilineEntrySetText(me, clipboard);
    }
    free(urls.items);
    free_clipboard_text(clipboard);
    uiBoxAppend(vbox, uiControl(me), 1);
    
    uiButton *btn = uiNewButton("Add to Queue");
    uiButton *cancel = uiNewButton("Cancel");
#ifdef _WIN32
    const uiWindowsButtonStyle cancel_style = { RGB(235, 240, 249), RGB(40, 59, 91), RGB(177, 192, 215), 7 };
    style_toolbar_button(btn, ICON_ADD, &primary_download_style);
    uiWindowsButtonSetStyle(cancel, &cancel_style);
#endif
    uiBox *actions = uiNewHorizontalBox();
    uiBoxSetPadded(actions, 1);
    uiBoxAppend(actions, uiControl(uiNewHorizontalBox()), 1);
    uiBoxAppend(actions, uiControl(cancel), 0);
    uiBoxAppend(actions, uiControl(btn), 0);
    uiBoxAppend(vbox, uiControl(actions), 0);
    
    ctx->win = win;
    ctx->urls_entry = me;
    g_active_add_urls_ctx = ctx;

    uiButtonOnClicked(btn, on_add_urls_submit, ctx);
    uiButtonOnClicked(cancel, on_add_urls_cancel, ctx);
    uiWindowOnClosing(win, on_child_window_closing, ctx);
    
    uiWindowSetChild(win, uiControl(vbox));
    gui_enable_window_persistence(win, &g_add_urls_window_config_id);
    uiControlShow(uiControl(win));
    uiControlSetFocus(uiControl(me));
}

static void on_add_clicked(uiButton *sender, void *data) {
    (void)sender; (void)data;

    char *url_text = uiEntryText(g_gui.url_entry);
    if (!url_text || url_text[0] == '\0') {
        uiFreeText(url_text);
        return;
    }

    char url[4096];
    strncpy(url, url_text, sizeof(url) - 1);
    url[sizeof(url) - 1] = '\0';
    uiFreeText(url_text);

    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        gui_log(LOG_ERROR, "Invalid URL — must start with http:// or https://");
        return;
    }

    task_queue_push(&g_url_queue, url);
    uiEntrySetText(g_gui.url_entry, "");
    char msg[512];
    snprintf(msg, sizeof(msg), "Queued: %.500s", url);
    gui_log(LOG_INFO, "%s", msg);
}

/* ------------------------------------------------------------------ */
/* Progress callback (invoked on main thread via uiQueueMain)          */
/* ------------------------------------------------------------------ */

void gui_on_progress(const ProgressUpdate *update, void *user_data) {
    (void)user_data;

    g_gui.active_download_id = update->status.id;

    /* Backend has fully freed this download.  Delete the GUI row and bail out
     * before any find_row / add_row call — that avoids resurrecting a ghost
     * row when a deferred worker cleanup arrives after on_remove_clicked. */
    if (update->marked_for_removal) {
        int idx = find_row_index(update->status.id);
        if (idx >= 0) {
            for (int j = idx; j < g_gui.row_count - 1; j++)
                g_gui.rows[j] = g_gui.rows[j + 1];
            g_gui.row_count--;
            if (g_downloads_model) uiTableModelRowDeleted(g_downloads_model, idx);
        }
        return;
    }

    DownloadRow *r = find_row(update->status.id);
    if (!r) {
        r = add_row(update->status.id, update->status.filename);
        if (!r) return;
    }

    /* Update stored data fields */
    DownloadState prev_state = r->status.state;
    {
        char prev_filename[sizeof(r->status.filename)];
        time_t prev_start_time = r->status.start_time;

        strncpy(prev_filename, r->status.filename, sizeof(prev_filename) - 1);
        prev_filename[sizeof(prev_filename) - 1] = '\0';
        r->status = update->status;
        if (update->status.filename[0] == '\0') {
            strncpy(r->status.filename, prev_filename, sizeof(r->status.filename) - 1);
            r->status.filename[sizeof(r->status.filename) - 1] = '\0';
        }
        if (r->status.start_time <= 0) {
            if (prev_start_time > 0) {
                r->status.start_time = prev_start_time;
            } else if (r->status.state == DOWNLOAD_STATE_RUNNING) {
                r->status.start_time = time(NULL);
            }
        }
    }
    /* --- SOUND NOTIFICATION HOOKS --- */
    if (prev_state != r->status.state) {
        if (prev_state == DOWNLOAD_STATE_QUEUED && r->status.state == DOWNLOAD_STATE_RUNNING) {
            play_sound("res/sounds/start_download.wav");
        } 
        else if (prev_state != DOWNLOAD_STATE_COMPLETED && r->status.state == DOWNLOAD_STATE_COMPLETED) {
            gui_log(LOG_SUCCESS, "Download completed: %s", r->status.filename);
            play_sound("res/sounds/complete_download.wav");
        } 
        else if (prev_state != DOWNLOAD_STATE_FAILED && r->status.state == DOWNLOAD_STATE_FAILED) {
            if (update->error_msg[0] != '\0')
                gui_log(LOG_FAIL, "Download failed: %s (%s)", r->status.filename, update->error_msg);
            play_sound("res/sounds/error_download.wav");
        }
    }
    /* -------------------------------- */

    int idx = find_row_index(update->status.id);
    if (idx >= 0 && g_downloads_model) uiTableModelRowChanged(g_downloads_model, idx);
}

/* ------------------------------------------------------------------ */
/* Window close callback                                                */
/* ------------------------------------------------------------------ */

static void begin_app_shutdown(void) {
    if (g_gui.shutdown_requested) return;

    gui_log(LOG_INFO, "[shutdown] begin_app_shutdown: starting");

    /* Destroy any open child windows before tearing down the app */
    if (g_active_add_urls_ctx) {
        gui_log(LOG_INFO, "[shutdown] destroying Add URLs window");
        on_child_window_closing(g_active_add_urls_ctx->win, g_active_add_urls_ctx);
        g_active_add_urls_ctx = NULL;
    }
    if (g_active_http_test_ctx) {
        gui_log(LOG_INFO, "[shutdown] destroying HTTP test window");
        destroy_http_test_window(g_active_http_test_ctx->win, g_active_http_test_ctx);
        g_active_http_test_ctx = NULL;
    }
    if (g_active_lua_test_ctx) {
        gui_log(LOG_INFO, "[shutdown] destroying Lua test window");
        destroy_lua_test_window(g_active_lua_test_ctx->win, g_active_lua_test_ctx);
        g_active_lua_test_ctx = NULL;
    }

    /* Post WM_CLOSE to any tool-script windows so their OnClosing
     * handlers fire and their Lua event loops can break. */
    gui_log(LOG_INFO, "[shutdown] requesting close of all Lua windows");
    libuilua_request_close_all_windows();

    persist_main_window_state();
    g_gui.shutdown_requested = 1;
    task_queue_shutdown(&g_url_queue);
    gui_shutdown();
    download_manager_shutdown();
    lua_engine_shutdown();

#ifdef _WIN32
    if (g_gui.app_icon && g_gui.app_icon_from_file) {
        DestroyIcon(g_gui.app_icon);
        g_gui.app_icon = NULL;
        g_gui.app_icon_from_file = 0;
    }
#endif
}

void gui_shutdown(void) {
    async_http_shutdown();
    if (!g_gui.url_worker_started) return;
    ludo_thread_join(g_gui.url_worker);
    g_gui.url_worker_started = 0;
}

void gui_cleanup(void) {
    LogPkt *pkt = take_activity_packets(1);
    while (pkt) {
        LogPkt *next = pkt->next;
        free(pkt);
        pkt = next;
    }
    if (g_gui.log_model) {
        uiFreeTableModel(g_gui.log_model);
        g_gui.log_model = NULL;
    }
    g_gui.log_table = NULL;
    g_gui.log_copy = NULL;
    if (g_downloads_model) {
        uiFreeTableModel(g_downloads_model);
        g_downloads_model = NULL;
    }
    g_downloads_table = NULL;
    free(g_gui.rows);
    g_gui.rows = NULL;
    g_gui.row_count = 0;
    g_gui.row_capacity = 0;
}

int gui_is_shutdown_requested(void) {
    return g_gui.shutdown_requested;
}

static int on_window_close(uiWindow *w, void *data) {
    (void)w; (void)data;
    gui_log(LOG_INFO, "[shutdown] on_window_close: calling begin_app_shutdown");
    begin_app_shutdown();
    gui_log(LOG_INFO, "[shutdown] on_window_close: calling uiQuit");
    uiQuit();
    gui_log(LOG_INFO, "[shutdown] on_window_close: done");
    return 1; /* destroy window */
}

static int on_should_quit(void *data) {
    (void)data;
    begin_app_shutdown();
    uiControlDestroy(uiControl(g_gui.window));
    return 1;
}

/* ========================================================================= */
/* Download Menu Callbacks                                                   */
/* ========================================================================= */
static void on_add_urls_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    show_add_urls_window();
}

static void on_pause_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    int acted = 0;
    for (int i = 0; i < g_gui.row_count; i++) {
        DownloadRow *r = &g_gui.rows[i];
        if (r->selected) {
            if (r->status.id > 0) {
                if (download_manager_pause(r->status.id)) {
                    acted++;
                }
            }
            r->selected = 0; /* clear selection */
        }
    }
    if (acted > 0) {
        gui_log(LOG_INFO, "Paused checked downloads");
        if (g_downloads_model) for (int j = 0; j < g_gui.row_count; j++) uiTableModelRowChanged(g_downloads_model, j);
    } else {
        gui_log(LOG_WARNING, "No action taken.");
    }
}

static void on_resume_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    int acted = 0;
    for (int i = 0; i < g_gui.row_count; i++) {
        DownloadRow *r = &g_gui.rows[i];
        if (r->selected) {
            if (r->status.id > 0) {
                if (download_manager_resume(r->status.id)) {
                    acted++;
                }
            }
            r->selected = 0; /* clear selection */
        }
    }
    if (acted > 0) {
        gui_log(LOG_INFO, "Resumed checked downloads");
        if (g_downloads_model) for (int j = 0; j < g_gui.row_count; j++) uiTableModelRowChanged(g_downloads_model, j);
    } else {
        gui_log(LOG_WARNING, "No action taken.");
    }
}

static void on_remove_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    int acted = 0;

    /* BEST PRACTICE: Iterate backwards when deleting from an array */
    for (int i = g_gui.row_count - 1; i >= 0; i--) {
        DownloadRow *r = &g_gui.rows[i];
        if (r->selected) {
            if (r->status.id > 0) {
                if (download_manager_remove(r->status.id)) {
                    acted++;
                    /* download_manager_remove dispatches a final marked_for_removal
                     * progress update for all states (immediately for stopped ones,
                     * deferred via the worker for RUNNING/QUEUED).  Either way,
                     * gui_on_progress owns the row deletion — skip it here to
                     * prevent a use-after-free / dangling-state mismatch. */
                    continue;
                }
            }

            /* Fallback: backend remove was not applicable (id == 0) or failed.
             * Clean up the GUI row directly so it does not become a zombie. */
            for (int j = i; j < g_gui.row_count - 1; j++) {
                g_gui.rows[j] = g_gui.rows[j + 1];
            }
            g_gui.row_count--;

            if (g_downloads_model) {
                uiTableModelRowDeleted(g_downloads_model, i);
            }
        }
    }

    if (acted > 0) {
        gui_log(LOG_INFO, "Removed checked downloads");
    } else {
        gui_log(LOG_WARNING, "No action taken.");
    }
}

static void on_open_download_folder_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    const char *dir = download_manager_get_output_dir();
    char abs_path[4096];

#ifdef _WIN32
    /* Resolve to absolute path for Windows Explorer */
    {
        wchar_t *dir_w = utf8_to_wide_dup(dir);
        wchar_t wide_buf[4096];
        wchar_t *abs_path_w = NULL;
        if (dir_w) {
            abs_path_w = _wfullpath(wide_buf, dir_w, sizeof(wide_buf) / sizeof(wide_buf[0]));
            if (!abs_path_w) abs_path_w = dir_w;
            if (wide_to_utf8(abs_path_w, abs_path, sizeof(abs_path))) {
                abs_path[sizeof(abs_path) - 1] = '\0';
            }
        }
        if (!abs_path_w || (INT_PTR)ShellExecuteW(NULL, L"open", abs_path_w, NULL, NULL, SW_SHOWNORMAL) <= 32) {
            gui_log(LOG_ERROR, "Failed to open download folder.");
        }
        free(dir_w);
    }
#else
    /* Resolve to absolute path for POSIX */
    if (!realpath(dir, abs_path)) {
        strncpy(abs_path, dir, sizeof(abs_path));
        abs_path[sizeof(abs_path) - 1] = '\0';
    }
    {
        pid_t pid;
#ifdef __APPLE__
        char *argv[] = { "open", abs_path, NULL };
#else
        char *argv[] = { "xdg-open", abs_path, NULL };
#endif
        if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
            gui_log(LOG_ERROR, "Failed to open download folder.");
        }
    }
#endif
}

static void on_change_download_folder_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    char *folder = uiOpenFolder(g_gui.window);
    if (!folder || folder[0] == '\0') {
        if (folder) uiFreeText(folder);
        return;
    }

    download_manager_set_output_dir(folder);
    ludo_config_set_output_dir(folder);

    char msg[1024];
    snprintf(msg, sizeof(msg), "Default output directory changed to: %s", folder);
    gui_log(LOG_INFO, "%s", msg);
    uiFreeText(folder);
}

/* ========================================================================= */
/* Tools Menu Callbacks                                                      */
/* ========================================================================= */
static void on_setting_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    // Open config.ini in current directory
#ifdef _WIN32
    if ((INT_PTR)ShellExecuteW(NULL, L"open", L"config.ini", NULL, NULL, SW_SHOWNORMAL) <= 32) {
        gui_log(LOG_ERROR, "Failed to open config.ini.");
    }
#else
    pid_t pid;
    char *argv[] = { "xdg-open", "config.ini", NULL };
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
        gui_log(LOG_ERROR, "Failed to open config.ini.");
    }
#endif
}

static void on_plugins_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    // Open plugins directory
#ifdef _WIN32
    if ((INT_PTR)ShellExecuteW(NULL, L"open", L"plugins", NULL, NULL, SW_SHOWNORMAL) <= 32) {
        gui_log(LOG_ERROR, "Failed to open plugins directory.");
    }
#else
    pid_t pid;
    char *argv[] = { "xdg-open", "plugins", NULL };
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
        gui_log(LOG_ERROR, "Failed to open plugins directory.");
    }
#endif
}

static void on_snippets_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    // Open snippets directory
#ifdef _WIN32
    if ((INT_PTR)ShellExecuteW(NULL, L"open", L"snippets", NULL, NULL, SW_SHOWNORMAL) <= 32) {
        gui_log(LOG_ERROR, "Failed to open snippets directory.");
    }
#else
    pid_t pid;
    char *argv[] = { "xdg-open", "snippets", NULL };
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
        gui_log(LOG_ERROR, "Failed to open snippets directory.");
    }
#endif
}

static void on_tools_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    // Open tools directory
#ifdef _WIN32
    if ((INT_PTR)ShellExecuteW(NULL, L"open", L"tools", NULL, NULL, SW_SHOWNORMAL) <= 32) {
        gui_log(LOG_ERROR, "Failed to open tools directory.");
    }
#else
    pid_t pid;
    char *argv[] = { "xdg-open", "tools", NULL };
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
        gui_log(LOG_ERROR, "Failed to open tools directory.");
    }
#endif
}

static void on_register_browser_ext_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;

    char summary[4096];
    int detected = browser_ext_detected_count();

    /* Detection comes first: never touch the registry for a browser that is
     * not installed, and tell the user when there is nothing to register. */
    if (detected == 0) {
        gui_log(LOG_WARNING, "No supported browser detected — nothing to register.");
        uiMsgBox(g_gui.window,
                 "Register Browser Extensions",
                 "No supported browser was found on this machine.\n\n"
                 "Supported browsers:\n"
                 "  Google Chrome\n"
                 "  Microsoft Edge\n"
                 "  Brave\n"
                 "  Vivaldi\n"
                 "  Opera\n"
                 "  Firefox / Firefox ESR");
        return;
    }

    browser_ext_register(summary, sizeof(summary));

    gui_log(LOG_INFO, "Browser extension registration: %d browser(s) detected.", detected);
    uiMsgBox(g_gui.window, "Register Browser Extensions", summary);
}

static void on_unregister_browser_ext_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;

    char summary[4096];
    /* Also run with no registry entries, so orphaned manifests are cleaned up. */
    int removed = browser_ext_unregister(summary, sizeof(summary));
    gui_log(LOG_INFO, "Removed %d browser extension registration(s) for this installation.", removed);
    uiMsgBox(g_gui.window, "Unregister Browser Extensions", summary);
}

static void on_browser_ext_status_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;

    char summary[4096];
    browser_ext_status(summary, sizeof(summary));

    gui_log(LOG_INFO, "Browser extension status: %d browser(s) detected.",
            browser_ext_detected_count());
    uiMsgBox(g_gui.window, "Browser Extension Status", summary);
}

static void on_http_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;

    // --- HTTP Test Window ---
    int window_width = 900;
    int window_height = 700;

    gui_get_window_size(LUDO_GUI_WINDOW_HTTP_TEST, 900, 700, &window_width, &window_height);
    uiWindow *win = uiNewWindow("HTTP Request Tester", window_width, window_height, 0);
    uiWindowSetMargined(win, 1);

    uiBox *vbox = uiNewVerticalBox();
    uiBoxSetPadded(vbox, 1);

    // add label + entry for URL input
    uiLabel *url_label = uiNewLabel("URL:");
    uiBoxAppend(vbox, uiControl(url_label), 0);
    uiEntry *url_entry = uiNewEntry();
    uiEntrySetText(url_entry, ludo_config_get_http_test_default_url());
    uiBoxAppend(vbox, uiControl(url_entry), 0);

    uiLabel *header_label = uiNewLabel("Headers: (optional)");
    uiBoxAppend(vbox, uiControl(header_label), 0);
    uiMultilineEntry *header_entry = uiNewMultilineEntry();
    uiMultilineEntrySetText(header_entry, ludo_config_get_http_test_default_headers());
    uiBoxAppend(vbox, uiControl(header_entry), 1);

    uiButton *send_btn = uiNewButton("Send HTTP Request");
    uiBoxAppend(vbox, uiControl(send_btn), 0);

    uiMultilineEntry *header_resp_entry = uiNewMultilineEntry();
    uiMultilineEntrySetReadOnly(header_resp_entry, 1);
    uiBoxAppend(vbox, uiControl(header_resp_entry), 1);

    uiMultilineEntry *output_entry = uiNewMultilineEntry();
    uiMultilineEntrySetReadOnly(output_entry, 1);
    uiBoxAppend(vbox, uiControl(output_entry), 1);

    HttpTestCtx *ctx = malloc(sizeof(HttpTestCtx));
    if (!ctx) {
        gui_log(LOG_ERROR, "[HTTP DEBUG] ctx alloc failed");
        uiControlDestroy(uiControl(win));
        return;
    }
    ctx->url_entry = url_entry;
    ctx->header_entry = header_entry;
    ctx->header_resp_entry = header_resp_entry;
    ctx->output_entry = output_entry;
    ctx->win = win;
    g_active_http_test_ctx = ctx;

    uiButtonOnClicked(send_btn, http_test_on_send, ctx);
    uiWindowSetChild(win, uiControl(vbox));
    gui_enable_window_persistence(win, &g_http_test_window_config_id);
    uiControlShow(uiControl(win));
    uiWindowOnClosing(win, destroy_http_test_window, ctx);
}

static void on_lua_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;

    // --- Lua Test Window ---
    int window_width = 960;
    int window_height = 640;

    gui_get_window_size(LUDO_GUI_WINDOW_LUA_TEST, 960, 640, &window_width, &window_height);
    uiWindow *win = uiNewWindow("Lua Script Tester", window_width, window_height, 0);
    uiWindowSetMargined(win, 1);

    uiBox *content_box = uiNewHorizontalBox();
    uiBoxSetPadded(content_box, 1);

    uiBox *snippet_box = uiNewVerticalBox();
    uiBoxSetPadded(snippet_box, 1);

    uiLabel *snippet_label = uiNewLabel("Snippets");
    uiBoxAppend(snippet_box, uiControl(snippet_label), 0);

    uiBox *editor_box = uiNewVerticalBox();
    uiBoxSetPadded(editor_box, 1);

    uiMultilineEntry *script_entry = uiNewMultilineEntry();
    // uiMultilineEntrySetPlaceholder(script_entry, ...) is not available in libui-ng; skip placeholder.
    uiBoxAppend(editor_box, uiControl(script_entry), 1);

    uiButton *exec_btn = uiNewButton("Execute Lua Script");
    uiBoxAppend(editor_box, uiControl(exec_btn), 0);

    uiMultilineEntry *output_entry = uiNewMultilineEntry();
    uiMultilineEntrySetReadOnly(output_entry, 1);
    uiBoxAppend(editor_box, uiControl(output_entry), 1);

    LuaTestCtx *ctx = malloc(sizeof(LuaTestCtx));
    if (!ctx) {
        gui_log(LOG_ERROR, "[LUA DEBUG] ctx alloc failed");
        uiControlDestroy(uiControl(win));
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->script_entry = script_entry;
    ctx->output_entry = output_entry;
    ctx->win = win;
    g_active_lua_test_ctx = ctx;
    load_snippets_from_dir(ctx, "snippets");
    ctx->snippet_model_handler.ctx = ctx;
    ctx->snippet_model_handler.handler.NumColumns = snippet_model_num_columns;
    ctx->snippet_model_handler.handler.ColumnType = snippet_model_column_type;
    ctx->snippet_model_handler.handler.NumRows = snippet_model_num_rows;
    ctx->snippet_model_handler.handler.CellValue = snippet_model_cell_value;
    ctx->snippet_model_handler.handler.SetCellValue = snippet_model_set_cell_value;
    ctx->snippet_model = uiNewTableModel(&ctx->snippet_model_handler.handler);
    {
        uiTableParams snippet_params;
        memset(&snippet_params, 0, sizeof(snippet_params));
        snippet_params.Model = ctx->snippet_model;
        ctx->snippet_table = uiNewTable(&snippet_params);
        uiTableAppendTextColumn(ctx->snippet_table, "Snippet", 0, uiTableModelColumnNeverEditable, NULL);
        uiTableHeaderSetVisible(ctx->snippet_table, 0);
        uiTableSetSelectionMode(ctx->snippet_table, uiTableSelectionModeOne);
        uiTableOnRowDoubleClicked(ctx->snippet_table, on_snippet_row_double_clicked, ctx);
        gui_apply_table_widths(ctx->snippet_table, LUDO_GUI_TABLE_SNIPPETS);
        uiBoxAppend(snippet_box, uiControl(ctx->snippet_table), 1);
    }

    uiBoxAppend(content_box, uiControl(snippet_box), 0);
    uiBoxAppend(content_box, uiControl(editor_box), 1);

    uiButtonOnClicked(exec_btn, lua_test_on_exec, ctx);

    uiWindowSetChild(win, uiControl(content_box));
    gui_enable_window_persistence(win, &g_lua_test_window_config_id);
    uiControlShow(uiControl(win));
    uiWindowOnClosing(win, destroy_lua_test_window, ctx);
}

static void on_tool_script_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    const char *path = (const char *)data;
    (void)sender; (void)w;
    lua_engine_run_script(path);
}

static void on_lua_ref_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    // Open Lua reference URL in default browser
#ifdef _WIN32
    if ((INT_PTR)ShellExecuteW(NULL, L"open", L"ludo_scripting.htm", NULL, NULL, SW_SHOWNORMAL) <= 32) {
        gui_log(LOG_ERROR, "Failed to open Lua reference URL.");
    }
#else
    pid_t pid;
    char *argv[] = { "xdg-open", "ludo_scripting.htm", NULL };
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
        gui_log(LOG_ERROR, "Failed to open Lua reference URL.");
    }
#endif    
}


static void on_about_clicked(uiMenuItem *sender, uiWindow *w, void *data) {
    (void)sender; (void)w; (void)data;
    char summary[256];
    snprintf(summary, sizeof(summary), "%s\n\nVersion %s", LUDO_DESCRIPTION, LUDO_VERSION_STR);
#ifdef _WIN32
    char details[128];
    snprintf(details, sizeof(details), "Windows %u-bit build\n%s\nlibui-ng",
             (unsigned int)(sizeof(void *) * 8), LUA_RELEASE);
    wchar_t *content = utf8_to_wide_dup(summary);
    wchar_t *build_details = utf8_to_wide_dup(details);
    wchar_t *contact = utf8_to_wide_dup("Contact " LUDO_COMPANY);
    TASKDIALOGCONFIG dialog = {0};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = (HWND)uiControlHandle(uiControl(g_gui.window));
    dialog.hInstance = GetModuleHandleW(NULL);
    dialog.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    dialog.pszWindowTitle = L"About Ludo";
    dialog.pszMainIcon = MAKEINTRESOURCEW(IDI_APP_ICON);
    dialog.pszMainInstruction = L"Ludo";
    dialog.pszContent = content;
    dialog.pszExpandedInformation = build_details;
    dialog.pszCollapsedControlText = L"Show build details";
    dialog.pszExpandedControlText = L"Hide build details";
    dialog.pszFooter = contact;

    HRESULT result = content && build_details && contact
        ? TaskDialogIndirect(&dialog, NULL, NULL, NULL) : E_OUTOFMEMORY;
    free(content);
    free(build_details);
    free(contact);
    if (SUCCEEDED(result)) return;
#endif
    char message[384];
    snprintf(message, sizeof(message), "%s\n\n%s\nlibui-ng\n\nContact %s",
             summary, LUA_RELEASE, LUDO_COMPANY);
    uiMsgBox(g_gui.window, "About Ludo", message);
}

/* ========================================================================= */
/* Menu Initialization (Must run BEFORE uiNewWindow)                         */
/* ========================================================================= */

#ifdef _WIN32
typedef struct {
    const char *label;
    const char *icon;
    void (*activate)(uiMenuItem *, uiWindow *, void *);
    uiWindowsButtonStyle style;
} ToolbarAction;

static void on_toolbar_clicked(uiButton *sender, void *data) {
    (void)sender;
    const ToolbarAction *action = data;
    action->activate(NULL, g_gui.window, NULL);
}

static uiBox *create_download_toolbar(void) {
    static ToolbarAction actions[] = {
        { "Add URLs", ICON_ADD, on_add_urls_clicked, { RGB(224, 238, 255), RGB(27, 73, 137), RGB(153, 185, 229), 7 } },
        { "Pause", ICON_PAUSE, on_pause_clicked, { RGB(255, 242, 214), RGB(105, 63, 8), RGB(218, 172, 102), 7 } },
        { "Resume", ICON_RESUME, on_resume_clicked, { RGB(222, 244, 232), RGB(22, 85, 57), RGB(143, 195, 167), 7 } },
        { "Remove", ICON_REMOVE, on_remove_clicked, { RGB(253, 232, 232), RGB(145, 37, 44), RGB(224, 158, 163), 7 } },
        { "Settings", ICON_SETTING, on_setting_clicked, { RGB(235, 240, 249), RGB(40, 59, 91), RGB(177, 192, 215), 7 } },
    };
    uiBox *toolbar = uiNewHorizontalBox();
    uiBoxSetPadded(toolbar, 1);
    for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
        ToolbarAction *action = &actions[i];
        uiButton *button = uiNewButton(action->label);
        style_toolbar_button(button, action->icon, &action->style);
        uiButtonOnClicked(button, on_toolbar_clicked, action);
        uiBoxAppend(toolbar, uiControl(button), 0);
    }
    return toolbar;
}
#endif

static void setup_menus(void) {
    uiMenu *menu;
    uiMenuItem *item;

    /* ---- 1. Download Menu ---- */
    menu = uiNewMenu("Download");
    item = uiMenuAppendItem(menu, "Add URLs\tCtrl+U");
    uiMenuItemOnClicked(item, on_add_urls_clicked, NULL);
    uiMenuAppendSeparator(menu);
    item = uiMenuAppendItem(menu, "Pause\tCtrl+P");
    uiMenuItemOnClicked(item, on_pause_clicked, NULL);
    item = uiMenuAppendItem(menu, "Resume\tCtrl+R");
    uiMenuItemOnClicked(item, on_resume_clicked, NULL);
    item = uiMenuAppendItem(menu, "Remove\tCtrl+Del");
    uiMenuItemOnClicked(item, on_remove_clicked, NULL);
    uiMenuAppendSeparator(menu); // Add a visual separator
    item = uiMenuAppendItem(menu, "Open Download Folder\tCtrl+O");
    uiMenuItemOnClicked(item, on_open_download_folder_clicked, NULL);
    item = uiMenuAppendItem(menu, "Change Download Folder\tCtrl+Shift+O");
    uiMenuItemOnClicked(item, on_change_download_folder_clicked, NULL);

    /* ---- 2. Tools Menu ---- */
    menu = uiNewMenu("Tools");
    item = uiMenuAppendItem(menu, "Setting\tCtrl+S");
    uiMenuItemOnClicked(item, on_setting_clicked, NULL);
    item = uiMenuAppendItem(menu, "Open Plugins Folder\tCtrl+Shift+P");
    uiMenuItemOnClicked(item, on_plugins_clicked, NULL);
    item = uiMenuAppendItem(menu, "Open Snippets Folder\tCtrl+Shift+S");
    uiMenuItemOnClicked(item, on_snippets_clicked, NULL);
    item = uiMenuAppendItem(menu, "Open Tools Folder\tCtrl+Shift+T");
    uiMenuItemOnClicked(item, on_tools_clicked, NULL);
    uiMenuAppendSeparator(menu);
    item = uiMenuAppendItem(menu, "Browser Extension Status");
    uiMenuItemOnClicked(item, on_browser_ext_status_clicked, NULL);
    item = uiMenuAppendItem(menu, "Register Browser Extensions");
    uiMenuItemOnClicked(item, on_register_browser_ext_clicked, NULL);
    item = uiMenuAppendItem(menu, "Unregister Browser Extensions");
    uiMenuItemOnClicked(item, on_unregister_browser_ext_clicked, NULL);
    uiMenuAppendSeparator(menu);
    /* Assuming on_http_clicked and on_lua_clicked were already updated to menu signatures */
    item = uiMenuAppendItem(menu, "HTTP Tester\tCtrl+H");
    uiMenuItemOnClicked(item, on_http_clicked, NULL);
    item = uiMenuAppendItem(menu, "LUA Tester\tCtrl+L");
    uiMenuItemOnClicked(item, on_lua_clicked, NULL);

    /* Tool scripts directly in tools/ (no subdirectory) — under Tools menu */
    {
        int root_count = 0;
        for (int i = 0; i < g_tool_script_count; i++) {
            if (g_tool_scripts[i].submenu[0] == '\0') root_count++;
        }
        if (root_count > 0) {
            uiMenuAppendSeparator(menu);
            for (int i = 0; i < g_tool_script_count; i++) {
                if (g_tool_scripts[i].submenu[0] != '\0') continue;
                item = uiMenuAppendItem(menu, g_tool_scripts[i].name);
                uiMenuItemOnClicked(item, on_tool_script_clicked, g_tool_scripts[i].path);
            }
        }
    }

    /* Sub-menus: one top-level menu per subdirectory */
    {
        /* Collect unique submenu names ordered by first occurrence */
        char seen[32][256];
        int seen_count = 0;
        for (int i = 0; i < g_tool_script_count; i++) {
            const char *sm = g_tool_scripts[i].submenu;
            if (sm[0] == '\0') continue;
            int dup = 0;
            for (int j = 0; j < seen_count; j++) {
                if (strcmp(seen[j], sm) == 0) { dup = 1; break; }
            }
            if (!dup && seen_count < 32) {
                strncpy(seen[seen_count], sm, 255);
                seen[seen_count][255] = '\0';
                seen_count++;
            }
        }
        for (int s = 0; s < seen_count; s++) {
            uiMenu *sub = uiNewMenu(seen[s]);
            for (int i = 0; i < g_tool_script_count; i++) {
                if (strcmp(g_tool_scripts[i].submenu, seen[s]) != 0) continue;
                item = uiMenuAppendItem(sub, g_tool_scripts[i].name);
                uiMenuItemOnClicked(item, on_tool_script_clicked, g_tool_scripts[i].path);
            }
        }
    }

    /* ---- 3. Help Menu ---- */
    menu = uiNewMenu("Help");
    item = uiMenuAppendItem(menu, "LUA Reference\tF1");
    uiMenuItemOnClicked(item, on_lua_ref_clicked, NULL);
    
    /* Cross-platform native standard for About */
    item = uiMenuAppendAboutItem(menu); 
    uiMenuItemOnClicked(item, on_about_clicked, NULL);
}

static int g_sort_col = -1;
static int g_sort_asc = 1;

static int cmp_rows(const void *a, const void *b) {
    DownloadRow *ra = (DownloadRow *)a;
    DownloadRow *rb = (DownloadRow *)b;
    int res = 0;
    switch (g_sort_col) {
        case 1: res = strcmp(ra->status.filename, rb->status.filename); break; /* Name */
        case 2: res = (ra->status.total_bytes > rb->status.total_bytes) - (ra->status.total_bytes < rb->status.total_bytes); break; /* Size */
        case 3: res = (ra->status.state > rb->status.state) - (ra->status.state < rb->status.state); break; /* Status */
        case 4: res = (ra->status.start_time > rb->status.start_time) - (ra->status.start_time < rb->status.start_time); break; /* Added */
        case 5: res = (ra->status.speed_bps > rb->status.speed_bps) - (ra->status.speed_bps < rb->status.speed_bps); break; /* Speed */
    }
    return g_sort_asc ? res : -res;
}

#ifndef _WIN32
/* Collect children that have already exited. Spawning does not wait on them,
   so without this each successful open would leave a zombie behind. WNOHANG
   keeps it off the GUI's critical path. */
static void reap_exited_children(void) {
    while (waitpid(-1, NULL, WNOHANG) > 0) { }
}
#endif

/* Handles double-click on a download row: opens the finished file with the
   system default handler. Rows that are not COMPLETED are ignored. */
static void on_download_row_double_clicked(uiTable *t, int row, void *data) {
    (void)t; (void)data;
    char path[2048];
    FILE *probe;

    if (row < 0 || row >= g_gui.row_count) return;
    DownloadRow *r = &g_gui.rows[row];

    if (r->status.state != DOWNLOAD_STATE_COMPLETED) {
        gui_log(LOG_INFO, "Download not completed yet: %s", r->status.filename);
        return;
    }
    if (!download_manager_get_path(r->status.id, path, sizeof(path)) || path[0] == '\0') {
        gui_log(LOG_ERROR, "Cannot resolve file path for: %s", r->status.filename);
        return;
    }
    probe = fopen_utf8(path, "rb");
    if (!probe) {
        /* Absent, or present but not readable — say what we know. */
        gui_log(LOG_ERROR, "Cannot access file: %s", path);
        return;
    }
    fclose(probe);
    gui_log(LOG_INFO, "Opening: %s", path);

#ifdef _WIN32
    /* ShellExecuteW resolves relative paths unreliably (SE_ERR_FNF), so make
       the path absolute first, as on_open_download_folder_clicked does. */
    {
        wchar_t *path_w = utf8_to_wide_dup(path);
        wchar_t wide_buf[4096];
        wchar_t *abs_path_w = NULL;
        if (path_w) {
            abs_path_w = _wfullpath(wide_buf, path_w, sizeof(wide_buf) / sizeof(wide_buf[0]));
            if (!abs_path_w) abs_path_w = path_w;
            if ((INT_PTR)ShellExecuteW(NULL, L"open", abs_path_w, NULL, NULL, SW_SHOWNORMAL) <= 32) {
                gui_log(LOG_ERROR, "Failed to open file: %s", path);
            }
            free(path_w);
        } else {
            gui_log(LOG_ERROR, "Failed to open file: %s", path);
        }
    }
#else
    {
        char abs_path[4096];
        pid_t pid;
        /* Openers leave their children unreaped; collect any that already
           exited so they do not pile up as zombies. Never blocks. */
        reap_exited_children();
        if (!realpath(path, abs_path)) {
            gui_log(LOG_ERROR, "Failed to open file: %s", path);
            return;
        }
#ifdef __APPLE__
        char *argv[] = { "open", abs_path, NULL };
#else
        char *argv[] = { "xdg-open", abs_path, NULL };
#endif
        if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
            gui_log(LOG_ERROR, "Failed to open file: %s", abs_path);
        }
    }
#endif
}

static void on_header_clicked(uiTable *t, int column, void *data) {
    (void)t; (void)data;
    /* Skip sorting for Checkbox (0), Progress (6), and Remove Button (7) */
    if (column == 0 || column >= 6) return; 

    if (g_sort_col == column) {
        g_sort_asc = !g_sort_asc; /* Reverse direction */
    } else {
        g_sort_col = column; 
        g_sort_asc = 1; 
    }

    qsort(g_gui.rows, g_gui.row_count, sizeof(DownloadRow), cmp_rows);

    /* Notify the model that every row has changed. libui-ng exposes no
       bulk-invalidation call (uiTableModelRowChanged maps 1:1 to LVM_UPDATE
       on Windows), so we send one notification per row. */
    for (int i = 0; i < g_gui.row_count; i++) {
        uiTableModelRowChanged(g_downloads_model, i);
    }
}

/* ------------------------------------------------------------------ */
/* gui_create                                                           */
/* ------------------------------------------------------------------ */

void gui_create(void) {
    /* IMPORTANT: Setup menus BEFORE creating the main window, as some platforms (e.g. macOS) require the menu to exist first for proper integration. */
    scan_tools_directory("tools");
    setup_menus();
    
    memset(&g_gui, 0, sizeof(g_gui));

    /* Outer window */
    int main_window_width = 800;
    int main_window_height = 600;

    gui_get_window_size(LUDO_GUI_WINDOW_MAIN, 800, 600, &main_window_width, &main_window_height);
    g_gui.window = uiNewWindow("LUDO - LUa DOwnloader", main_window_width, main_window_height, 1);
    uiWindowSetMargined(g_gui.window, 1);
    uiWindowOnClosing(g_gui.window, on_window_close, NULL);
    uiOnShouldQuit(on_should_quit, NULL);

#ifdef _WIN32
    set_main_window_icon();
    uiWindowsWindowSetBackgroundColor(g_gui.window, RGB(242, 246, 252));
#endif

    /* Root vertical box */
    uiBox *root = uiNewVerticalBox();
    uiBoxSetPadded(root, 1);

    /* ---- URL input row ---- */
    uiBox *input_row = uiNewHorizontalBox();
    uiBoxSetPadded(input_row, 1);

    /* ---- URL Label ---- */
    uiLabel *url_label = uiNewLabel("URL");
#ifdef _WIN32
    uiWindowsLabelSetTextColor(url_label, RGB(40, 59, 91));
#endif
    uiBoxAppend(input_row, uiControl(url_label), 0);

    /* ---- URL Entry and Add Button ---- */
    g_gui.url_entry = uiNewEntry();
    uiEntrySetText(g_gui.url_entry, "");
    uiBoxAppend(input_row, uiControl(g_gui.url_entry), 1 /* stretchy */);

#ifdef _WIN32
    g_gui.tb_add = uiNewButton("Add Download");
    style_toolbar_button(g_gui.tb_add, ICON_ADD, &primary_download_style);
#else
    g_gui.tb_add = uiNewButton(" +  Add Download ");
#endif
    uiButtonOnClicked(g_gui.tb_add, on_add_clicked, NULL);
    uiBoxAppend(input_row, uiControl(g_gui.tb_add), 0);

    uiBoxAppend(root, uiControl(input_row), 0);
#ifdef _WIN32
    uiBoxAppend(root, uiControl(create_download_toolbar()), 0);
#endif

    /* Table model handler */
    memset(&g_downloads_mh, 0, sizeof(g_downloads_mh));
    g_downloads_mh.NumColumns = downloads_modelNumColumns;
    g_downloads_mh.ColumnType = downloads_modelColumnType;
    g_downloads_mh.NumRows = downloads_modelNumRows;
    g_downloads_mh.CellValue = downloads_modelCellValue;
    g_downloads_mh.SetCellValue = downloads_modelSetCellValue;

    /* Create the table model and table */
    g_downloads_model = uiNewTableModel(&g_downloads_mh);
    uiTableParams tp;
    memset(&tp, 0, sizeof(tp));
    tp.Model = g_downloads_model;
    tp.RowBackgroundColorModelColumn = -1;
    uiTable *t = uiNewTable(&tp);
    g_downloads_table = t;

    /* Handle header clicks for sorting */
    uiTableHeaderOnClicked(t, on_header_clicked, NULL);
    uiTableOnRowDoubleClicked(t, on_download_row_double_clicked, NULL);

    /* Append columns in new order: id, name, size, status, added, speed, progress */
    uiTableAppendCheckboxColumn(t, "#", 0, uiTableModelColumnAlwaysEditable);
    uiTableAppendTextColumn(t, "Name", 1, uiTableModelColumnNeverEditable, NULL);
    uiTableAppendTextColumn(t, "Size", 2, uiTableModelColumnNeverEditable, NULL);
    uiTableAppendTextColumn(t, "Status", 3, uiTableModelColumnNeverEditable, NULL);
    uiTableAppendTextColumn(t, "Added", 4, uiTableModelColumnNeverEditable, NULL);
    uiTableAppendTextColumn(t, "Speed", 5, uiTableModelColumnNeverEditable, NULL);
    uiTableAppendProgressBarColumn(t, "Progress", 6);
#ifdef _WIN32
    const uiWindowsProgressBarStyle progress_style = { RGB(228, 237, 248), RGB(17, 127, 103), RGB(180, 197, 221), 0 };
    uiWindowsTableSetProgressBarStyle(t, &progress_style);
#endif
    uiTableAppendButtonColumn(t, "@", 7, 8);
    gui_apply_table_widths(t, LUDO_GUI_TABLE_DOWNLOADS);
#ifdef _WIN32
    style_table_header(t);
#endif

    uiBoxAppend(root, uiControl(t), 1);

    uiBoxAppend(root, uiControl(uiNewHorizontalSeparator()), 0);

    /* ---- Log area ---- */
    uiBox *log_header = uiNewHorizontalBox();
    uiButton *log_toggle = uiNewButton("Hide Activity Log");
    uiButtonOnClicked(log_toggle, on_activity_toggle, NULL);
    uiBoxAppend(log_header, uiControl(log_toggle), 0);
    uiBoxSetPadded(log_header, 1);
    g_gui.log_copy = uiNewButton("Copy Message");
#ifdef _WIN32
    const uiWindowsButtonStyle log_action_style = { RGB(235, 240, 249), RGB(40, 59, 91), RGB(177, 192, 215), 7 };
    style_toolbar_button(log_toggle, ICON_MINUS, &log_action_style);
    style_toolbar_button(g_gui.log_copy, ICON_COPY, &log_action_style);
#endif
    uiButtonOnClicked(g_gui.log_copy, on_activity_copy, NULL);
    uiControlDisable(uiControl(g_gui.log_copy));
    uiBoxAppend(log_header, uiControl(g_gui.log_copy), 0);
    uiBoxAppend(root, uiControl(log_header), 0);

    activity_first = activity_count = 0;
    g_gui.log_model = uiNewTableModel(&activity_handler);
    uiTableParams log_params = { .Model = g_gui.log_model, .RowBackgroundColorModelColumn = LOG_BACKGROUND_COL };
    g_gui.log_table = uiNewTable(&log_params);
    uiTableSetSelectionMode(g_gui.log_table, uiTableSelectionModeZeroOrMany);
    uiTableOnSelectionChanged(g_gui.log_table, on_activity_selection_changed, NULL);
    uiTableTextColumnOptionalParams severity = { .ColorModelColumn = LOG_COLOR_COL };
    uiTableAppendTextColumn(g_gui.log_table, "Time", LOG_TIME_COL, uiTableModelColumnNeverEditable, NULL);
    uiTableAppendTextColumn(g_gui.log_table, "Level", LOG_LEVEL_COL, uiTableModelColumnNeverEditable, &severity);
    uiTableAppendTextColumn(g_gui.log_table, "Message", LOG_MESSAGE_COL, uiTableModelColumnNeverEditable, NULL);
    uiTableColumnSetWidth(g_gui.log_table, 0, 80);
    uiTableColumnSetWidth(g_gui.log_table, 1, 90);
    uiTableColumnSetWidth(g_gui.log_table, 2, main_window_width > 380 ? main_window_width - 205 : 175);
#ifdef _WIN32
    style_table_header(g_gui.log_table);
#endif
    uiBoxAppend(root, uiControl(g_gui.log_table), 1 /* stretchy */);
    while (atomic_flag_test_and_set(&activity_lock)) {}
    activity_accepting = 1;
    atomic_flag_clear(&activity_lock);

    uiWindowSetChild(g_gui.window, uiControl(root));
    gui_enable_window_persistence(g_gui.window, &g_main_window_config_id);
    uiControlShow(uiControl(g_gui.window));
    paste_clipboard_url_if_empty();
    uiWindowOnFocusChanged(g_gui.window, on_clipboard_window_focus_changed, NULL);
#ifdef _WIN32
    HWND main_hwnd = (HWND)uiControlHandle(uiControl(g_gui.window));
    if (SetWindowSubclass(main_hwnd, clipboard_window_proc, 0, 0))
        AddClipboardFormatListener(main_hwnd);
#endif

    /* Register progress callback with the download manager */
    download_manager_set_progress_cb(gui_on_progress, NULL);

    async_http_init();

    /* Start a worker thread that feeds URLs from the queue to the Lua engine */
    if (ludo_thread_create(&g_gui.url_worker, url_worker_thread, NULL) == 0) {
        g_gui.url_worker_started = 1;
    } else {
        gui_log(LOG_ERROR, "Failed to start URL worker thread.");
    }
    /* gui_shutdown() joins this worker after the URL queue is shut down. */
    
    {
        char msg[256];
        snprintf(msg, sizeof(msg), "LUDO v%s - %s (%s)", LUDO_VERSION_STR, LUDO_DESCRIPTION, LUDO_COMPANY);
        gui_log(LOG_INFO, "%s", msg);
        lua_engine_info();
    }
    
    gui_log(LOG_INFO, "Ready. Paste a URL and click [Add Download].");
}
