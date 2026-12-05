/* Ludo content script.
 *
 * Deliberately minimal: it only notices the media element the user Alt+Shift
 * clicks (players rendered as <div> cannot be reached by the context menu) and
 * asks the service worker to queue it. Nothing here touches page globals or
 * injects DOM, so it stays invisible on every site.
 */

/* Site players that expose the real media URL on the element itself. */
const PLAYER_SELECTOR = 'video[src], audio[src], video source[src]';

function absolute(url) {
    try {
        return new URL(url, location.href).href;
    } catch (e) {
        return '';
    }
}

function clickHandler(event) {
    const target = event.target;
    if (!target || typeof target.closest !== 'function') return;

    const media = target.closest(PLAYER_SELECTOR);
    if (!media) return;

    if (!(event.altKey && event.shiftKey)) return;

    const src = media.currentSrc || media.src || media.getAttribute('src');
    const url = absolute(src);
    if (!url) return;

    event.preventDefault();
    event.stopPropagation();

    chrome.runtime.sendMessage({
        type: 'ludo:download',
        url: url,
        documentUrl: location.href
    });
}

document.addEventListener('click', clickHandler, true);
