/* Ludo native messaging client.
 *
 * Talks to ludo_nativehost.exe over Chrome's native-messaging stdio framing
 * (4-byte little-endian length prefix + UTF-8 JSON). The host forwards the
 * request to the running Ludo GUI through its ludo_ipc named pipe and pipes
 * the reply straight back, so the wire format here is exactly what
 * src/ipc/wenativehost.c handle_message() expects.
 */

const LUDO_HOST_NAME = 'com.ludo.download_manager';

let nextId = 1;
let port = null;
const pending = new Map();

function toResult(response) {
    const ok = !!response && response.result === '1';
    return {
        ok,
        error: (response && response.error) || (ok ? '' : 'unknown_error'),
        raw: response || null
    };
}

function failAll(reason) {
    for (const [, entry] of pending) {
        clearTimeout(entry.timer);
        entry.resolve({ ok: false, error: reason, raw: null });
    }
    pending.clear();
}

function resetPort(portFailed) {
    if (port) {
        try {
            port.disconnect();
        } catch (e) {
            /* already gone */
        }
    }
    port = null;
    failAll(portFailed ? 'host_disconnected' : 'host_reconnecting');
}

function connect() {
    if (port) return port;

    try {
        port = chrome.runtime.connectNative(LUDO_HOST_NAME);
    } catch (e) {
        port = null;
        return null;
    }

    port.onMessage.addListener((response) => {
        const id = response && response.id ? String(response.id) : '';
        const entry = pending.get(id);
        if (!entry) return;
        pending.delete(id);
        clearTimeout(entry.timer);
        entry.resolve(toResult(response));
    });

    port.onDisconnect.addListener(() => {
        const msg = chrome.runtime.lastError ? chrome.runtime.lastError.message : '';
        resetPort(true);
        if (msg) hostDiag('native host disconnected: ' + msg);
    });

    return port;
}

let lastDiag = '';

function hostDiag(message) {
    /* connection diagnostics only — avoids log spam from every request */
    if (message === lastDiag) return;
    lastDiag = message;
    console.warn('[Ludo] ' + message);
}

/* Send one request to the host and resolve with {ok, error, raw}. */
function send(type, payload, timeoutMs) {
    const p = connect();
    if (!p) {
        return Promise.resolve({ ok: false, error: 'host_unavailable', raw: null });
    }

    const id = String(nextId++);
    const envelope = Object.assign({ id, type }, payload || {});

    return new Promise((resolve) => {
        const timer = setTimeout(() => {
            if (pending.has(id)) {
                pending.delete(id);
                resolve({ ok: false, error: 'timeout', raw: null });
            }
        }, timeoutMs || 20000);

        pending.set(id, { resolve, timer });

        try {
            p.postMessage(envelope);
        } catch (e) {
            pending.delete(id);
            clearTimeout(timer);
            resetPort(true);
            resolve({ ok: false, error: 'send_failed', raw: null });
        }
    });
}

/* handshake — also the cheapest way to find out whether the host is installed.
 * The host answers with {"id","error","version"} and no "result" field, so
 * a raw reply carrying no error means the host is alive and reachable. */
async function ping() {
    const r = await send('handshake', {}, 8000);
    const raw = r.raw;
    const reached = !!raw && !raw.error;
    return {
        ok: reached,
        error: reached ? '' : (raw ? (raw.error || 'host_error') : r.error),
        version: reached && raw.version ? raw.version : '',
        raw: raw
    };
}

/* Ask the Ludo window to focus; the host launches it when it is not running. */
function showWindow() {
    return send('window', { window: { action: 'show', needWait: '0' } }, 15000);
}

/* options.catched === true marks a takeover: Ludo is about to cancel the
 * browser's own copy, so the URL must be fetched directly. Routing it through
 * a plugin would queue only a page URL, and if plugin extraction then failed
 * both copies would be gone. The host maps this flag to the direct path. */
function createDownloads(urls, options) {
    const opt = options || {};
    const downloads = urls.map((url) => {
        const item = {
            url,
            userAgent: opt.userAgent || '',
            documentUrl: opt.documentUrl || '',
            httpReferer: opt.httpReferer || opt.documentUrl || '',
            httpCookies: opt.httpCookies || ''
        };
        if (opt.httpPostData) item.httpPostData = opt.httpPostData;
        if (opt.httpCookieRecords?.length) item.httpCookieRecords = opt.httpCookieRecords;
        return item;
    });

    return send('create_downloads', {
        create_downloads: {
            downloads,
            catchedDownloads: opt.catched === true ? '1' : '0'
        }
    }, 30000);
}

/* Video pages (facebook/instagram/tiktok/x) are routed by the host to Ludo's
 * Lua plugin worker rather than fetched as a plain file. The reply nests its
 * status under videoSniffer and carries no top-level "result". */
async function createVideoDownload(url) {
    const r = await send('video_sniffer', {
        video_sniffer: { name: 'CreateVideoDownloadFromUrl', webPageUrl: url, frameUrl: url }
    }, 30000);

    const raw = r.raw;
    if (!raw) return { ok: false, error: r.error, raw: null };

    const inner = (raw.videoSniffer && raw.videoSniffer.result) || '0';
    const ok = inner === '1' && !raw.error;
    return {
        ok,
        error: ok ? '' : (raw.error || 'unsupported_video_page'),
        raw
    };
}

export {
    LUDO_HOST_NAME,
    connect,
    ping,
    send,
    showWindow,
    createDownloads,
    createVideoDownload
};
