/* Ludo extension service worker.
 *
 * Responsibilities:
 *  - build the right-click menu entries
 *  - intercept browser downloads that look like media (dm.logic "catch" mode)
 *  - hand URLs to the native host, which forwards them to the Ludo GUI
 */

import {
    ping,
    createDownloads,
    createVideoDownload,
    showWindow
} from './native.js';
const MENU_LINK = 'ludo-download-link';
const MENU_MEDIA = 'ludo-download-media';
const MENU_PAGE = 'ludo-download-page';
const MENU_SHOW = 'ludo-show-window';

const VIDEO_HOSTS = [
    'facebook.com',
    'fb.watch',
    'instagram.com',
    'tiktok.com',
    'twitter.com',
    'x.com'
];

const VIDEO_EXTENSIONS = [
    '.mp4', '.m4v', '.mkv', '.webm', '.avi', '.mov', '.flv', '.wmv', '.ts'
];

/* Archives, installers and disk images: the types worth handing to Ludo. */
const BINARY_EXTENSIONS = [
    '.zip', '.7z', '.rar', '.tar', '.gz', '.tgz', '.bz2', '.xz', '.lz',
    '.cab', '.iso', '.img', '.exe', '.msi', '.msp', '.msix', '.appx',
    '.pkg', '.dmg', '.deb', '.rpm', '.apk', '.jar', '.whl', '.nupkg',
    '.crx', '.xpi', '.pdf'
];

const MEDIA_EXTENSIONS = VIDEO_EXTENSIONS.concat([
    '.mp3', '.m4a', '.aac', '.flac', '.wav', '.ogg', '.opus'
], BINARY_EXTENSIONS);

const DEFAULTS = {
    catchDownloads: true,
    minSize: 1048576,
    skipExtensions: ''
};

/* ------------------------------------------------------------------ */
/* settings                                                            */
/* ------------------------------------------------------------------ */

async function loadSettings() {
    const stored = await chrome.storage.local.get(DEFAULTS);
    return Object.assign({}, DEFAULTS, stored);
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

function hostOf(url) {
    try {
        return new URL(url).hostname.toLowerCase();
    } catch (e) {
        return '';
    }
}

function isVideoPage(url) {
    const host = hostOf(url);
    if (!host) return false;
    return VIDEO_HOSTS.some((h) => host === h || host.endsWith('.' + h));
}

/* Extensions that name a *page* or script rather than a file. A path ending in
 * one of these is a download endpoint, so the real name has to come from the
 * resolved filename or a filename parameter. */
const SCRIPT_EXTENSIONS = new Set([
    '.php', '.asp', '.aspx', '.jsp', '.jspx', '.cgi', '.do', '.action',
    '.pl', '.py', '.rb', '.html', '.htm', '.shtml'
]);

/* Query parameters that conventionally carry the filename. Only these are
 * scanned: treating every query value as a possible filename produces both
 * false matches (`?ref=guide.pdf` on a .exe download) and false vetoes. */
const FILENAME_PARAMS = new Set([
    'file', 'filename', 'name', 'dl', 'download', 'target', 'path',
    'attachment', 'f'
]);

/* Last dot-delimited token of a path or filename, lowercased. */
function extensionOf(name) {
    if (!name) return '';
    const clean = String(name).split(/[?#]/)[0];
    const slash = Math.max(clean.lastIndexOf('/'), clean.lastIndexOf('\\'));
    const base = clean.slice(slash + 1);
    const dot = base.lastIndexOf('.');
    return dot <= 0 ? '' : base.slice(dot).toLowerCase();
}

/* The single extension that should decide this download.
 *
 * Order of trust:
 *   1. item.filename   — Chrome has already applied Content-Disposition and
 *                        the URL, so it is the best name available. It is a
 *                        *proposed* name though: empty, extensionless, or
 *                        script-like values are not trustworthy.
 *   2. URL path        — ignored when it is a script extension (download.php).
 *   3. recognised filename query parameters (?file=setup.exe).
 *
 * Returns '' when nothing usable is found, in which case the caller leaves the
 * download to the browser. */
function resolveExtension(item) {
    const fromFilename = extensionOf(item && item.filename);
    if (fromFilename && !SCRIPT_EXTENSIONS.has(fromFilename)) return fromFilename;

    let parsed = null;
    try {
        parsed = new URL((item && (item.finalUrl || item.url)) || '');
    } catch (e) {
        parsed = null;
    }
    if (!parsed) return '';

    const fromPath = extensionOf(parsed.pathname);
    if (fromPath && !SCRIPT_EXTENSIONS.has(fromPath)) return fromPath;

    for (const key of FILENAME_PARAMS) {
        const value = parsed.searchParams.get(key);
        if (!value) continue;
        const fromQuery = extensionOf(value);
        if (fromQuery && !SCRIPT_EXTENSIONS.has(fromQuery)) return fromQuery;
    }

    return '';
}

function parseExtensionList(text) {
    return String(text || '')
        .split(',')
        .map((s) => s.trim().toLowerCase())
        .filter(Boolean)
        .map((s) => (s.startsWith('.') ? s : '.' + s));
}

/* Decide from the single strongest candidate, so one unrelated query value
 * cannot veto a real download and one script path cannot mask it. */
function looksLikeDownloadable(item, settings) {
    const ext = resolveExtension(item);
    if (!ext) return false;
    if (parseExtensionList(settings.skipExtensions).includes(ext)) return false;
    return MEDIA_EXTENSIONS.includes(ext);
}

/* Downloads Ludo cannot reproduce: POST bodies and in-memory blobs. Handing
 * these over would lose the payload, so they stay in the browser. */
function cannotHandOver(item) {
    const url = (item && item.url) || '';
    return /^(blob|data|filesystem):/i.test(url) || !!item.byExtensionId;
}

function notify(title, message) {
    chrome.notifications.create({
        type: 'basic',
        iconUrl: 'icons/icon128.png',
        title: title,
        message: message || ''
    });
}

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */

async function dispatchPage(url) {
    const r = isVideoPage(url)
        ? await createVideoDownload(url)
        : await createDownloads([url], { documentUrl: url });

    if (!r.ok) {
        notify('Ludo', 'Could not queue page: ' + r.error);
    }
    return r;
}

async function dispatchDownload(item) {
    const r = await createDownloads([item.url], {
        userAgent: item.userAgent || '',
        httpReferer: item.referrer || '',
        documentUrl: item.documentUrl || ''
    });

    if (!r.ok) {
        notify('Ludo', 'Could not queue download: ' + r.error);
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* menus                                                               */
/* ------------------------------------------------------------------ */

function buildMenus() {
    chrome.contextMenus.removeAll(() => {
        chrome.contextMenus.create({
            id: MENU_LINK,
            title: 'Download with Ludo',
            contexts: ['link']
        });
        chrome.contextMenus.create({
            id: MENU_MEDIA,
            title: 'Download media with Ludo',
            contexts: ['video', 'audio', 'image']
        });
        chrome.contextMenus.create({
            id: MENU_PAGE,
            title: 'Download this page with Ludo',
            contexts: ['page']
        });
        chrome.contextMenus.create({
            id: MENU_SHOW,
            title: 'Show Ludo window',
            contexts: ['page', 'link', 'video', 'audio', 'image', 'action']
        });
    });
}

chrome.runtime.onInstalled.addListener(() => {
    buildMenus();
});

chrome.runtime.onStartup.addListener(() => {
    buildMenus();
});

chrome.contextMenus.onClicked.addListener((info, tab) => {
    const documentUrl = (tab && tab.url) || info.pageUrl || '';

    if (info.menuItemId === MENU_SHOW) {
        showWindow();
        return;
    }

    if (info.menuItemId === MENU_LINK && info.linkUrl) {
        if (isVideoPage(info.linkUrl)) {
            createVideoDownload(info.linkUrl);
        } else {
            createDownloads([info.linkUrl], {
                documentUrl: documentUrl,
                httpReferer: documentUrl
            });
        }
        return;
    }

    if (info.menuItemId === MENU_MEDIA && info.srcUrl) {
        createDownloads([info.srcUrl], {
            documentUrl: documentUrl,
            httpReferer: documentUrl
        });
        return;
    }

    if (info.menuItemId === MENU_PAGE && documentUrl) {
        dispatchPage(documentUrl);
    }
});

/* ------------------------------------------------------------------ */
/* download interception                                               */
/* ------------------------------------------------------------------ */

/* Cookies are only readable from the worker; content scripts cannot do it. */
async function cookiesFor(url) {
    try {
        const list = await chrome.cookies.getAll({ url });
        return list.filter((c) => !c.partitionKey).map((c) => ({
            domain: c.domain,
            hostOnly: c.hostOnly,
            path: c.path,
            secure: c.secure,
            session: c.session,
            expirationDate: c.expirationDate,
            name: c.name,
            value: c.value
        }));
    } catch (e) {
        return [];
    }
}

/* Takeover handshake.
 *
 * Chrome's contract for onDeterminingFilename: return true to answer
 * asynchronously, then call suggest() exactly once. Returning true and never
 * calling suggest() does NOT cancel the download — it leaves Chrome waiting for
 * a filename decision, so the download stalls. That is why suggest() must be
 * called on every path, including the takeover path, and the browser copy is
 * cancelled explicitly and only after Ludo has confirmed it accepted the job.
 *
 * A successful native-message send is not an acceptance: the host answers with
 * result "1" only once the GUI has actually queued the download.
 */
chrome.downloads.onDeterminingFilename?.addListener((item, suggest) => {
    const documentUrl = item.referrer || '';

    const answer = (decision) => {
        /* One suggest() per download, whatever the outcome. */
        try {
            if (decision && decision.filename) {
                suggest({ filename: decision.filename });
            } else {
                suggest();
            }
        } catch (e) {
            /* already answered — nothing further to do */
        }
    };

    (async () => {
        const settings = await loadSettings();
        if (!settings.catchDownloads) return null;
        if (cannotHandOver(item)) return null;
        if (!looksLikeDownloadable(item, settings)) return null;

        /* fileSize is normally 0 here: the size arrives with the response
         * headers, after this event. Only filter on a real number. */
        if (settings.minSize > 0 &&
            typeof item.fileSize === 'number' && item.fileSize > 0 &&
            item.fileSize < settings.minSize) {
            return null;
        }

        const cookies = await cookiesFor(item.url);
        const r = await createDownloads([item.url], {
            userAgent: item.userAgent || '',
            httpReferer: documentUrl,
            documentUrl: documentUrl,
            httpCookieRecords: cookies,
            /* Takeover: this copy is cancelled once Ludo acknowledges, so the
             * URL must go straight to a download, never to a plugin that only
             * queues the page. */
            catched: true
        });

        /* Only an explicit result "1" counts as acceptance. Anything else —
         * timeout, host missing, GUI refused — hands the download back. */
        if (!r || !r.ok || (cookies.length && r.raw?.scopedCookiesAccepted !== true))
            return null;

        return { takenOver: true };
    })().then((decision) => {
        if (decision && decision.takenOver) {
            /* Ludo owns it: drop the browser copy, then answer Chrome so it
             * stops waiting on this download. */
            chrome.downloads.cancel(item.id, () => {
                void chrome.runtime.lastError;
                answer(null);
            });
            notify('Ludo', 'Caught: ' + (item.filename || item.url));
            return;
        }
        answer(null);
    }).catch(() => {
        answer(null);
    });

    return true; /* asynchronous: answer() above calls suggest() */
});

/* ------------------------------------------------------------------ */
/* popup messaging                                                     */
/* ------------------------------------------------------------------ */

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    (async () => {
        switch (message && message.type) {
            case 'ludo:ping':
                sendResponse(await ping());
                break;
            case 'ludo:show-window':
                sendResponse(await showWindow());
                break;
            case 'ludo:download': {
                const urls = Array.isArray(message.urls) ? message.urls : [message.url];
                const list = urls.filter(Boolean);
                if (!list.length) {
                    sendResponse({ ok: false, error: 'no_url' });
                    break;
                }
                const single = list.length === 1 ? list[0] : null;
                sendResponse(single && isVideoPage(single)
                    ? await createVideoDownload(single)
                    : await createDownloads(list, {
                        documentUrl: message.documentUrl || '',
                        httpReferer: message.documentUrl || '',
                        userAgent: message.userAgent || ''
                    }));
                break;
            }
            default:
                sendResponse({ ok: false, error: 'unknown_message' });
        }
    })();
    return true; /* keep the channel open for the async reply */
});

/* No eager connect here: the port would spawn wenativehost.exe on every
 * service-worker wake (Chrome tears down idle workers after ~30 s). The port is
 * opened on first use instead, which is one cold start on the first click. */
