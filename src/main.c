#include "lua_engine.h"
#include "download_manager.h"
#include "config.h"
#include "thread_queue.h"
#include "platform_utils.h"
#ifndef BUILD_CONSOLE
#include "http_module.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

/* ------------------------------------------------------------------ */
/* Global URL task queue                                               */
/* ------------------------------------------------------------------ */
TaskQueue g_url_queue;

/* ------------------------------------------------------------------ */
/* Common subsystem init/shutdown (shared by console, script, GUI)    */
/* ------------------------------------------------------------------ */

static int ludo_subsystem_init(const LudoConfig *cfg) {
    if (task_queue_init(&g_url_queue, cfg ? cfg->url_queue_capacity : 256) != 0) {
        fprintf(stderr, "Failed to initialise task queue\n");
        return 0;
    }
    if (!download_manager_init(cfg ? cfg->max_thread : 2,
                               cfg ? cfg->output_dir : "downloads/")) {
        fprintf(stderr, "Failed to initialise download manager\n");
        task_queue_shutdown(&g_url_queue);
        task_queue_destroy(&g_url_queue);
        return 0;
    }
    lua_engine_init();
    lua_engine_load_plugins(cfg ? cfg->plugin_dir : "plugins");
    return 1;
}

static void ludo_subsystem_shutdown(void) {
    task_queue_shutdown(&g_url_queue);
    download_manager_shutdown();
    lua_engine_shutdown();
    task_queue_destroy(&g_url_queue);
}

#ifdef BUILD_CONSOLE
/* ================================================================== */
/* Console-only build (ludocon)                                       */
/* ================================================================== */

#include "console_log.h"

#ifdef _WIN32
#include <windows.h>
#include "platform_utils.h"
#endif

/* Signal handler for Ctrl+C — sets flag for graceful shutdown */
static volatile sig_atomic_t g_shutdown_requested = 0;

static void console_signal_handler(int sig) {
    (void)sig;
    g_shutdown_requested = 1;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "ludocon — Ludo console download manager\n"
        "\n"
        "Usage:\n"
        "  %s [url]                  Process a single URL\n"
        "  %s [url1] [url2] ...      Process multiple URLs\n"
        "  %s --file [path]          Read URLs from file (one per line)\n"
        "  %s -f [path]              Same as --file\n"
        "  %s --help | -h            Show this help\n"
        "\n"
        "Examples:\n"
        "  %s https://www.youtube.com/watch?v=abc123\n"
        "  %s --file urls.txt\n"
        "  %s https://t.me/channel/123 https://www.bilibili.com/video/BV13x41117TL\n",
        prog, prog, prog, prog, prog, prog, prog, prog);
}

#ifdef _WIN32
static void msleep(int ms) { Sleep((DWORD)ms); }
#else
#include <unistd.h>
static void msleep(int ms) { usleep((unsigned int)(ms * 1000)); }
#endif

static int has_active_downloads(void) {
    return download_manager_has_active();
}

static int console_process_url(lua_State *L, const char *url) {
    if (lua_engine_process_url_l(L, url)) return 1;

    fprintf(stderr, "[ludo] No plugin for URL — starting direct download: %.440s\n", url);
    if (download_manager_add(url, download_manager_get_output_dir(), DOWNLOAD_NOW,
                             NULL, NULL, NULL, NULL, NULL, NULL) > 0) {
        return 1;
    }
    fprintf(stderr, "[ludo] Could not queue direct download: %.440s\n", url);
    return 0;
}

int main(int argc, char *argv[]) {
    const char *file_path = NULL;
    int urls_from_args = 0;
    int show_help = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            show_help = 1; break;
        }
        if (strcmp(argv[i], "--file") == 0 || strcmp(argv[i], "-f") == 0) {
            file_path = (i + 1 < argc) ? argv[++i] : NULL;
            if (!file_path) show_help = 1;
            continue;
        }
        if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n\n", argv[i]);
            show_help = 1; break;
        }
        urls_from_args++;
    }
    if (show_help || (urls_from_args == 0 && !file_path)) {
        print_usage(argc > 0 ? argv[0] : "ludocon");
        return show_help ? 0 : 1;
    }

    /* Make a relative --file path absolute against the launch directory, then
       run from the executable's directory so config.ini and relative asset
       paths resolve no matter where the process was started. */
    char file_path_abs[4096];
    if (file_path && path_absolute(file_path, file_path_abs, sizeof(file_path_abs)))
        file_path = file_path_abs;
    chdir_to_app_dir();

    if (!ludo_config_init("config.ini"))
        fprintf(stderr, "Warning: failed to load config.ini\n");
    const LudoConfig *cfg = ludo_config_get();

    if (!ludo_subsystem_init(cfg)) {
        ludo_config_shutdown();
        return 1;
    }

    /* Report missing plugins separately from direct-download fallback. Relative
     * plugin paths resolve against the executable's directory. */
    lua_engine_info();
    if (lua_engine_plugin_count() == 0) {
        fprintf(stderr,
                "Warning: no plugins loaded from \"%s\". URLs will be attempted "
                "as direct downloads. To enable plugins, run the installed copy "
                "(cmake --install).\n",
                cfg ? cfg->plugin_dir : "plugins");
    }

    signal(SIGINT, console_signal_handler);

    lua_State *L = lua_engine_create_state();
    if (!L) {
        fprintf(stderr, "Failed to create Lua state\n");
        ludo_subsystem_shutdown();
        ludo_config_shutdown();
        return 1;
    }

    int total = 0, handled = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--file") || !strcmp(argv[i], "-f")) { i++; continue; }
        if (argv[i][0] == '-') continue;
        total++;
        fprintf(stderr, "Processing: %s\n", argv[i]);
        if (console_process_url(L, argv[i])) handled++;
    }

    if (file_path) {
#ifdef _WIN32
        wchar_t *wp = utf8_to_wide_dup(file_path);
        FILE *f = wp ? _wfopen(wp, L"r") : NULL;
        free(wp);
#else
        FILE *f = fopen(file_path, "r");
#endif
        if (!f) {
            fprintf(stderr, "Cannot open: %s\n", file_path);
        } else {
            char line[4096];
            while (fgets(line, sizeof(line), f)) {
                size_t len = strlen(line);
                while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
                    line[--len] = '\0';
                if (len == 0 || line[0] == '#' || line[0] == ';') continue;
                total++;
                fprintf(stderr, "Processing: %s\n", line);
                if (console_process_url(L, line)) handled++;
            }
            fclose(f);
        }
    }

    lua_engine_close_state(L);

    /* Drain anything a plugin delegated through ludo.addURL(). The GUI build
       has url_worker_thread() for this; without an equivalent here, a plugin
       that queues a resolved URL (playlist expansion, embed delegation) would
       report success while nothing was ever processed. Same policy as the GUI
       worker: a plugin match runs the pipeline, otherwise download directly. */
    {
        lua_State *drain_L = lua_engine_create_state();
        if (drain_L) {
            URLTask task;
            /* try_pop, so the loop ends when the queue empties: a delegated
               URL may itself delegate, so keep going until it is drained. */
            while (task_queue_try_pop(&g_url_queue, &task)) {
                total++;
                fprintf(stderr, "Processing queued: %s\n", task.url);
                if (console_process_url(drain_L, task.url)) handled++;
            }
            lua_engine_close_state(drain_L);
        } else {
            fprintf(stderr, "Failed to create Lua state for queued URLs\n");
        }
    }

    while (has_active_downloads() && !g_shutdown_requested) msleep(500);

    if (g_shutdown_requested) {
        fprintf(stderr, "\nInterrupted — pausing active downloads...\n");
        download_manager_prepare_for_shutdown();
    }
    msleep(500);

    fprintf(stderr, "\nDone: %d / %d URLs handled\n", handled, total);

    ludo_subsystem_shutdown();
    ludo_config_shutdown();
    return 0;
}

#else
/* ================================================================== */
/* GUI build (ludo / ludo-debug)                                      */
/* ================================================================== */

#include "gui.h"
#include "ipc/ludo_native_messaging.h"
#include "ui.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include "platform_utils.h"
#endif

/* ------------------------------------------------------------------ */
/* Entry point                                                          */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

#include "platform_utils.h"

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev,
                   LPSTR lpCmdLine, int nCmdShow)
{
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nCmdShow;
#else
int main(int argc, char *argv[])
{
    (void)argc; (void)argv;
#endif

    /* -------------------------------------------------------------- */
    /* Early-Check: Headless script mode                              */
    /* Parsed before the working directory is changed so that a        */
    /* relative -s path still resolves against the launch directory.   */
    /* -------------------------------------------------------------- */
    char *script_path = NULL;

#ifdef _WIN32
    int argc_w = 0;
    LPWSTR *argv_w = CommandLineToArgvW(GetCommandLineW(), &argc_w);
    if (argv_w) {
        for (int i = 1; i < argc_w; i++) {
            char arg_utf8[4096];
            if (wide_to_utf8(argv_w[i], arg_utf8, sizeof(arg_utf8)) && arg_utf8[0] != '\0') {
                if (strcmp(arg_utf8, "--script") == 0 || strcmp(arg_utf8, "-s") == 0) {
                    if (i + 1 < argc_w) {
                        char next_utf8[4096];
                        if (wide_to_utf8(argv_w[i+1], next_utf8, sizeof(next_utf8))) {
                            script_path = malloc(strlen(next_utf8) + 1);
                            if (!script_path) {
                                fprintf(stderr, "Error: out of memory copying script path\n");
                                LocalFree(argv_w);
                                return 1;
                            }
                            strcpy(script_path, next_utf8);
                        } else {
                            fprintf(stderr, "Error: failed to convert script path encoding\n");
                            LocalFree(argv_w);
                            ludo_config_shutdown();
                            return 1;
                        }
                    } else {
                        fprintf(stderr, "Error: --script requires a script path\n");
                        LocalFree(argv_w);
                        ludo_config_shutdown();
                        return 1;
                    }
                    break;
                }
            }
        }
        /* Keep argv_w for GUI URL dispatch or the script-mode cleanup. */
    }
#else
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--script") == 0 || strcmp(argv[i], "-s") == 0) {
            if (i + 1 < argc) {
                script_path = malloc(strlen(argv[i+1]) + 1);
                if (!script_path) {
                    fprintf(stderr, "Error: out of memory copying script path\n");
                    return 1;
                }
                strcpy(script_path, argv[i+1]);
            } else {
                fprintf(stderr, "Error: --script requires a script path\n");
                ludo_config_shutdown();
                return 1;
            }
            break;
        }
    }
#endif

    if (script_path) {
        char abs_path[4096];
        if (path_absolute(script_path, abs_path, sizeof(abs_path))) {
            char *tmp = (char *)realloc(script_path, strlen(abs_path) + 1);
            if (tmp) {
                script_path = tmp;
                strcpy(script_path, abs_path);
            }
        }
    }

    /* Run from the executable's directory so relative asset paths
       (config.ini, plugins/, res/, lualib/) resolve no matter how the
       process was launched. */
    chdir_to_app_dir();

    if (!ludo_config_init("config.ini")) {
        fprintf(stderr, "Failed to load config.ini\n");
    }
    const LudoConfig *cfg = ludo_config_get();
    // dm_log_init();

    if (script_path) {
        /* Initialise libui first so scripts that use async HTTP callbacks
           (uiQueueMain requires libui's utility window, created in uiInit)
           and the UI bindings work. */
        uiInitOptions sopts;
        memset(&sopts, 0, sizeof(sopts));
        sopts.Size = sizeof(uiInitOptions);
        const char *serr = uiInit(&sopts);
        if (serr) {
            fprintf(stderr, "uiInit error: %s\n", serr);
#ifdef _WIN32
            wchar_t *swerr = utf8_to_wide_dup(serr);
            MessageBoxW(NULL, swerr ? swerr : L"uiInit error", L"LUDO startup error", MB_ICONERROR | MB_OK);
            free(swerr);
            if (argv_w) LocalFree(argv_w);
#endif
            uiFreeInitError(serr);
            free(script_path);
            ludo_config_shutdown();
            return 1;
        }
        if (!ludo_subsystem_init(cfg)) {
            uiUninit();
            free(script_path);
#ifdef _WIN32
            if (argv_w) LocalFree(argv_w);
#endif
            ludo_config_shutdown();
            return 1;
        }
        async_http_init();
        int script_ok = lua_engine_run_script(script_path);
        async_http_shutdown();
        ludo_subsystem_shutdown();
        uiUninit();
        free(script_path);
#ifdef _WIN32
        if (argv_w) LocalFree(argv_w);
#endif
        ludo_config_shutdown();
        return script_ok ? 0 : 1;
    }

    /* -------------------------------------------------------------- */
    /* 1. Initialise libui                                              */
    /* -------------------------------------------------------------- */
    uiInitOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.Size = sizeof(uiInitOptions);
    const char *err = uiInit(&opts);
    if (err) {
        fprintf(stderr, "uiInit error: %s\n", err);
#ifdef _WIN32
        wchar_t *werr = utf8_to_wide_dup(err);
        MessageBoxW(NULL, werr ? werr : L"uiInit error", L"LUDO startup error", MB_ICONERROR | MB_OK);
        free(werr);
        if (argv_w) LocalFree(argv_w);
#endif
        uiFreeInitError(err);
        return 1;
    }

    /* -------------------------------------------------------------- */
    /* 2-4. Initialise subsystems (task queue, download manager, Lua)  */
    /* -------------------------------------------------------------- */
    if (!ludo_subsystem_init(cfg)) {
#ifdef _WIN32
        if (argv_w) LocalFree(argv_w);
#endif
        uiUninit();
        ludo_config_shutdown();
        return 1;
    }
    ludo_native_messaging_start();

    /* --------------------------------------------------------------------- */
    /* 5. Build, display the GUI and sync it with the download manager state */
    /* --------------------------------------------------------------------- */
    gui_create();
    download_manager_sync_ui();

    /* --------------------------------------------------------------------- */
    /* 5b. Process command-line arguments (URLs)                             */
    /* --------------------------------------------------------------------- */
#ifdef _WIN32
    if (argv_w) {
        for (int i = 1; i < argc_w; i++) {
            char arg_utf8[4096];
            if (wide_to_utf8(argv_w[i], arg_utf8, sizeof(arg_utf8)) && arg_utf8[0] != '\0') {
                if (strcmp(arg_utf8, "--script") == 0 || strcmp(arg_utf8, "-s") == 0) {
                    i++;  // skip the script path too
                    continue;
                }
                task_queue_push(&g_url_queue, arg_utf8);
            }
        }
        LocalFree(argv_w);
    }
#else
    for (int i = 1; i < argc; i++) {
        if (!argv[i] || strlen(argv[i]) == 0) continue;
        if (strcmp(argv[i], "--script") == 0 || strcmp(argv[i], "-s") == 0) {
            i++;  // skip the script path too
            continue;
        }
        task_queue_push(&g_url_queue, argv[i]);
    }
#endif

    /* -------------------------------------------------------------- */
    /* 6. Enter the libui event loop (blocks until window is closed)  */
    /* -------------------------------------------------------------- */
    uiMain();

    /* -------------------------------------------------------------- */
    /* 7. Tear down (in reverse order)                                  */
    /* -------------------------------------------------------------- */
    ludo_native_messaging_stop();
    task_queue_shutdown(&g_url_queue);
    if (!gui_is_shutdown_requested()) gui_shutdown();
    download_manager_shutdown();
    lua_engine_shutdown();
    task_queue_destroy(&g_url_queue);
    gui_cleanup();
    ludo_config_shutdown();
    uiUninit();
    return 0;
}
#endif /* BUILD_CONSOLE */
