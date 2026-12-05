#ifndef LUDO_BROWSER_EXT_H
#define LUDO_BROWSER_EXT_H

#include <stddef.h>

/*
 * browser_ext — manage the native-messaging host registration for the bundled
 * browser extension, across every installed Chromium-based browser
 * (Chrome, Edge, Brave, Vivaldi, Opera).
 *
 * Registration writes the native-messaging host manifest next to the
 * executable and points the browser's NativeMessagingHosts registry key at it,
 * which is what the browser checks when an extension calls
 * runtime.connectNative(). Detection runs first: browsers that are not
 * installed are never touched, and existing entries are inspected before being
 * overwritten so the report can say whether anything actually changed.
 */

/*
 * Report the registration state of every installed browser into `summary`
 * without modifying anything. Returns the number of browsers that already have
 * a valid entry pointing at this installation.
 */
int browser_ext_status(char *summary, size_t summary_sz);

/*
 * Sniff the installed browsers and register the host with each of them.
 * Existing entries are checked first: one that already points at the right
 * manifest is left alone and reported as up to date, a stale one is rewritten.
 * `summary` receives a human readable, multi-line report (may be NULL).
 * Returns the number of browsers whose entry is valid after the call.
 */
int browser_ext_register(char *summary, size_t summary_sz);

/*
 * Remove the host manifest and the NativeMessagingHosts entry from every
 * browser that has one, installed or not. Browsers without an entry are
 * reported and left untouched. Returns the number of entries removed.
 */
int browser_ext_unregister(char *summary, size_t summary_sz);

/* Number of Chromium-based browsers detected on this machine. */
int browser_ext_detected_count(void);

/*
 * Number of browsers that currently have a native-messaging entry, whether it
 * is valid or stale. Lets callers decide whether unregistering has anything to
 * do without parsing the human readable report.
 */
int browser_ext_existing_entry_count(void);

#endif /* LUDO_BROWSER_EXT_H */
