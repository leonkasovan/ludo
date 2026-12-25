#ifndef LUDO_GUI_H
#define LUDO_GUI_H

#include "download_manager.h"

#ifndef BUILD_CONSOLE
/* Log message severity */
typedef enum {
    LOG_INFO    = 0,
    LOG_SUCCESS = 1,
    LOG_WARNING = 2,
    LOG_ERROR   = 3,
    LOG_DEBUG   = 4,
    LOG_FAIL    = 5
} LogLevel;

/*
 * Build and display the main application window.
 * Must be called from the GUI (main) thread after uiInit().
 */
void gui_create(void);

/*
 * Stop and join background GUI-owned worker threads.
 * Must be called during app teardown after the URL queue is shut down.
 */
void gui_shutdown(void);

/*
 * Release GUI-owned resources after the main window has been destroyed.
 * Must be called after uiMain() returns and before uiUninit().
 */
void gui_cleanup(void);

/* Return non-zero if shutdown has been requested */
int gui_is_shutdown_requested(void);

/*
 * Append a message to the on-screen log panel.
 * Thread-safe: routes to the main thread via uiQueueMain when needed.
 */
void gui_log(LogLevel level, const char *fmt, ...);

/*
 * Progress update callback — registered with download_manager.
 * Called on the GUI thread via uiQueueMain.
 */
void gui_on_progress(const ProgressUpdate *update, void *user_data);

#endif /* !BUILD_CONSOLE */

#endif /* LUDO_GUI_H */
