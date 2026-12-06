/* Ludo extension options page. */

const DEFAULTS = {
    catchDownloads: true,
    minSize: 1048576,
    skipExtensions: ''
};

const catchEl = document.getElementById('catchDownloads');
const minSizeEl = document.getElementById('minSize');
const skipEl = document.getElementById('skipExtensions');
const savedEl = document.getElementById('saved');

async function load() {
    const stored = await chrome.storage.local.get(DEFAULTS);
    catchEl.checked = !!stored.catchDownloads;
    minSizeEl.value = stored.minSize;
    skipEl.value = stored.skipExtensions;
    if (!chrome.downloads.onDeterminingFilename) {
        catchEl.checked = false;
        catchEl.disabled = minSizeEl.disabled = skipEl.disabled = true;
        savedEl.textContent = 'Automatic takeover is unavailable in this browser. Use Send to Ludo instead.';
    }
}

async function save() {
    await chrome.storage.local.set({
        catchDownloads: catchEl.checked,
        minSize: Math.max(0, parseInt(minSizeEl.value, 10) || 0),
        skipExtensions: skipEl.value
    });
    savedEl.textContent = 'Saved';
    setTimeout(() => { savedEl.textContent = ''; }, 1500);
}

catchEl.addEventListener('change', save);
minSizeEl.addEventListener('change', save);
skipEl.addEventListener('change', save);

load();
