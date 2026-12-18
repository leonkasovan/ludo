# Ludo Browser Extension

Send downloads from the browser to Ludo.

## How the pieces fit

```
browser extension  ──stdio (native messaging)──▶  wenativehost.exe
                                                        │
                                                 named pipe ludo_ipc
                                                        ▼
                                                   ludo.exe (GUI)
```

* **`browser_ext/`** — shared MV3 extension source, packaged separately for Chromium and Firefox.
* **`src/ipc/wenativehost.c`** — the native host Chrome spawns. It answers
  `handshake` itself and forwards `create_downloads`, `video_sniffer` and
  `window` to Ludo over the `ludo_ipc` pipe.
* **`src/ipc/ludo_native_messaging.c`** — Ludo's server side of `ludo_ipc`,
  started automatically at launch.

Wire format in both directions is Chrome's native-messaging framing: a 4-byte
little-endian length followed by UTF-8 JSON.

## Registration

Ludo writes the host manifest and the per-browser registry keys itself, from
the **Tools** menu:

| Menu item | What it does |
|---|---|
| **Browser Extension Status** | Read-only. Checks the registry path, manifest JSON and extension ID, and host executable. Reports `[ok]`, `[stale]`, or `[none]`. |
| **Register Browser Extensions** | Checks each entry first, writes only the missing or stale ones, and leaves valid entries untouched. |
| **Unregister Browser Extensions** | Removes registrations for the running Ludo copy and cleans up its unreferenced manifests. Leaves other Ludo copies registered. |

Status and Register probe for installed browsers. Unregister also checks entries left by removed browsers:

| Browser | Detected by |
|---|---|
| Google Chrome | `HKCU\Software\Google\Chrome`, updater key, or `chrome.exe` |
| Microsoft Edge | `HKCU\Software\Microsoft\Edge`, `HKLM\...\EdgeUpdate`, or `msedge.exe` |
| Brave | `HKCU\Software\BraveSoftware\Brave-Browser`, updater key, or `brave.exe` |
| Vivaldi | `HKCU\Software\Vivaldi` or `vivaldi.exe` |
| Opera | `HKCU\Software\Opera Software` or `opera.exe` |
| Firefox / Firefox ESR | Mozilla Firefox registry keys or `firefox.exe` |

Registering a browser means two things:

1. write `com.ludo.download_manager.json` next to `ludo.exe`, pointing at the
   absolute path of `wenativehost.exe`, with
   `allowed_origins: ["chrome-extension://jidabadbdocbfjnlneanlmlebkapnocn/"]`
2. set `HKCU\Software\<vendor>\NativeMessagingHosts\com.ludo.download_manager`
   to that manifest path

Firefox uses a separate `com.ludo.download_manager.firefox.json` with
`allowed_extensions: ["ludo@leonkasovan.github.io"]`. Its registry key is
`HKCU\Software\Mozilla\NativeMessagingHosts\com.ludo.download_manager`.
Registry writes go to `HKCU`, so no administrator rights are needed.

### Existing entries are checked, not overwritten

Before writing, each browser's current entry is read back and classified:

| Existing value | Action |
|---|---|
| absent | written, reported `[added]` |
| points at the current manifest | left alone, reported `already registered` |
| points at a missing or different manifest | rewritten, reported `[added]` |

The manifest file itself is only rewritten when its content would change, so
re-running **Register** is a true no-op and does not churn file timestamps.

Unregistering removes the registry value, then the now-empty per-host key, and
finally the manifest — but only once no browser still references it. A browser
whose entry survives an uninstall is still cleaned up, because unregister checks
the entry rather than whether the browser is installed.

## Building the extension

There is nothing to compile — it ships as source. The `browser_ext` target
stages and validates it:

```bash
cmake --build build --target browser_ext
```

It runs `browser_ext/verify.cmake`, which:

* stages the Chromium manifest in `build/browser_ext/` and the Firefox manifest in `build/browser_ext_firefox/`
* checks `manifest.json` parses and is `manifest_version: 3`
* checks every `.js` / `.html` / `.css` / `.png` / `.svg` path the manifest
  mentions actually exists
* checks the pinned extension ID in `src/browser_ext.c` still matches the one
  documented here, and that `manifest.json` still carries a `key`

Those are exactly the mistakes Chrome reports only as *"Failed to load
extension"* with no detail, so they are worth failing at build time. The target
is not part of the default build; run it explicitly, or just
`cmake --install build --prefix install`, which copies the unpacked extension to
`install/browser_ext/` and `install/browser_ext_firefox/`.

## Installing the extension

The extension is not on the Chrome Web Store. Load it unpacked:

1. Run `cmake --install build --prefix install` so `install/browser_ext/` is
   up to date.
2. Open `chrome://extensions` (or `edge://extensions`, `brave://extensions`,
   `vivaldi://extensions`).
3. Enable **Developer mode**.
4. **Load unpacked** → select `install/browser_ext/` (or `browser_ext/` from
   the repo when iterating).
5. In Ludo: **Tools → Register Browser Extensions**. Do this *after* loading the
   extension, then reload the extension once so it picks up the new host entry.
6. Click the toolbar icon — the popup should read **Connected to Ludo**.

The extension ID must be `jidabadbdocbfjnlneanlmlebkapnocn`. It is pinned by the
`key` field in `manifest.json`, so loading unpacked gives that ID rather than a
random one. If Chrome shows a different ID, the extension will be refused by the
native host with *"Access to the specified native messaging host is forbidden"* —
the `allowed_origins` entry no longer matches.

That `key` was derived from a 2048-bit RSA key; the ID is the first 128 bits of
SHA-256 over the DER-encoded public key, hex mapped onto `a`–`p`. If you
regenerate the key you must update the ID in **all three** places:
`manifest.json` (`key`), `src/browser_ext.c` (`LUDO_EXT_ID`), and this README.
`cmake --build build --target browser_ext` fails when they disagree.

### Firefox and Firefox ESR (Windows)

1. Install Ludo and run **Tools → Register Browser Extensions** from the copy you want Firefox to use.
2. Open `about:debugging#/runtime/this-firefox`, select **Load Temporary Add-on**, and choose `install/browser_ext_firefox/manifest.json`.
3. Use the toolbar popup or context menu to send a page, link, or media URL to Ludo. Automatic download takeover is Chromium-only.

The temporary add-on is removed when Firefox restarts. Persistent installation in standard Firefox requires a Mozilla-signed add-on; the unpacked package is not signed.

#### Persistent installation for development

Use **Firefox Developer Edition** with a separate development profile. The
setting below disables add-on signature checks for the entire profile, so do
not use it in your everyday browsing profile. This does not work in standard
Firefox Release.

1. Open `about:profiles` in Firefox Developer Edition, create a profile for
   Ludo development, and launch it.
2. In that profile, open `about:config` and set
   `xpinstall.signatures.required` to `false`.
3. Build and install Ludo, then run this command from the repository root:

   ```bash
   cmake -E chdir install/browser_ext_firefox cmake -E tar cf ../ludo-firefox-dev.xpi --format=zip manifest.json icons src
   ```

   This puts `manifest.json` at the archive root and writes asset paths with
   forward slashes. Do not use Windows PowerShell's `Compress-Archive`: it can
   store backslashes, so Firefox installs the add-on but cannot find its popup
   or icons.

4. In the development profile, open `about:addons`, click the gear icon,
   choose **Install Add-on From File…**, and select `ludo-firefox-dev.xpi`.
5. From the Ludo copy you want to use, run **Tools → Register Browser
   Extensions**. Restart Firefox Developer Edition and check that the add-on
   is still installed and that its toolbar popup reports a connection.

To update the development build, repackage and reinstall the `.xpi`. Keep the
Gecko add-on ID `ludo@leonkasovan.github.io` unchanged so it matches the native
host manifest. When finished, remove the development profile or reset
`xpinstall.signatures.required` to restore signature enforcement.

## Troubleshooting

| Symptom | Cause |
|---|---|
| Popup says *Host not registered* | Run **Tools → Register Browser Extensions**, then reload the extension. |
| *Access to the specified native messaging host is forbidden* | Extension ID ≠ `LUDO_EXT_ID` in `src/browser_ext.c`. |
| *Specified native messaging host not found* | Registry entry points at a deleted manifest — check **Browser Extension Status** for `[stale]` and re-register. |
| Connects, but downloads do nothing | `wenativehost.exe` reached Ludo but IPC failed; see `install/ludo.log` and `install/wenativehost.log`. |
| Nothing at all in `wenativehost.log` | Chrome never spawned the host — registration is missing or the browser had to be restarted. |

## Features

* Right-click a link → **Download with Ludo**
* Right-click media → **Download media with Ludo**
* Right-click the page → **Download this page with Ludo** (video-page hosts are
  routed to Ludo's Lua plugin worker instead of being fetched as a file)
* **Show Ludo window** in the context menu and the popup
* Popup: connection status + one-click page download
* Options: toggle download capture, minimum size, skip extensions

Captured downloads send the browser's own `User-Agent`, `Referer`, and cookies
so servers that gate on a session keep working.

## Known limits

* Chromium only. Firefox uses a different `manifest.json` dialect and a
  registry-based `allowed_extensions` list; it is not handled.
* The `downloads.onDeterminingFilename` capture path needs the `downloads`
  permission, which shows as "Read your download history" at install time.
* `chrome.downloads.cancel` cannot be undone — if the browser download is
  cancelled but Ludo refuses the URL, the file must be downloaded again.
* Extension ID changes if `manifest.json`'s `key` is edited, and then
  `LUDO_EXT_ID` in `src/browser_ext.c` goes stale and Chrome silently rejects
  `connectNative` with "Access to the specified native messaging host is
  forbidden".
