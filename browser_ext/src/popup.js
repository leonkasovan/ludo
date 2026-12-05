/* Ludo extension popup. */

const statusEl = document.getElementById('status');
const pageBtn = document.getElementById('page');
const windowBtn = document.getElementById('window');
const optionsLink = document.getElementById('options');

let activeTab = null;

function setStatus(text, kind) {
    statusEl.textContent = text;
    statusEl.className = kind || '';
}

function send(message) {
    return new Promise((resolve) => {
        chrome.runtime.sendMessage(message, (response) => {
            void chrome.runtime.lastError; /* popup may close mid-call */
            resolve(response || { ok: false, error: 'no_response' });
        });
    });
}

async function init() {
    const r = await send({ type: 'ludo:ping' });
    if (r.ok) {
        setStatus('Connected to Ludo', 'ok');
    } else if (r.error === 'host_unavailable' || r.error === 'send_failed') {
        setStatus('Host not registered — run Tools → Register Browser Extensions in Ludo', 'err');
    } else {
        setStatus('Ludo is not running (will launch on demand)', '');
    }

    const tabs = await chrome.tabs.query({ active: true, currentWindow: true });
    activeTab = tabs && tabs[0] ? tabs[0] : null;

    if (!activeTab || !activeTab.url || !/^https?:/i.test(activeTab.url)) {
        pageBtn.disabled = true;
        pageBtn.textContent = 'This page cannot be downloaded';
    }
}

pageBtn.addEventListener('click', async () => {
    if (!activeTab) return;
    pageBtn.disabled = true;
    setStatus('Sending to Ludo...');
    const r = await send({
        type: 'ludo:download',
        url: activeTab.url,
        documentUrl: activeTab.url
    });
    setStatus(r.ok ? 'Sent to Ludo' : 'Failed: ' + r.error, r.ok ? 'ok' : 'err');
    pageBtn.disabled = false;
});

windowBtn.addEventListener('click', async () => {
    const r = await send({ type: 'ludo:show-window' });
    setStatus(r.ok ? 'Ludo window opened' : 'Failed: ' + r.error, r.ok ? 'ok' : 'err');
});

optionsLink.addEventListener('click', (event) => {
    event.preventDefault();
    chrome.runtime.openOptionsPage();
});

init();
