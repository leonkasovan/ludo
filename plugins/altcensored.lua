-- altcensored.lua
--
-- Ludo plugin for altcensored.com videos.
-- Ported from yt-dlp altcensored.py (AltCensoredIE).
--
-- altcensored mirrors YouTube videos that were removed, storing each one as an
-- archive.org item named "youtube-<video id>". The extractor therefore does no
-- media extraction of its own: it maps the watch URL onto the archive.org item
-- and delegates. This plugin does the same via ludo.addURL(), so the
-- archiveorg plugin handles the actual files.
--
-- AltCensoredChannelIE is not ported.

local plugin = { name = "AltCensored", version = "20261205", creator = "Ludo" }

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "altcensored.com" and host ~= "www.altcensored.com" then return false end
    -- /watch?v=<id> or /embed/<id>
    return url:match("^https?://[^/]+/watch%?v=[^/?#]+") ~= nil
        or url:match("^https?://[^/]+/embed/[^/?#]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("[?&]v=([^/?#&]+)") or url:match("/embed/([^/?#]+)")
    if not video_id then
        ludo.logError("AltCensored: could not extract video id from " .. url)
        return
    end

    ludo.logInfo("AltCensored: " .. video_id .. " → archive.org item youtube-" .. video_id)

    -- Confirm the item exists before handing it to the archive.org plugin, so a
    -- removed mirror reports a clear error instead of a stray download.
    local item = "https://archive.org/details/youtube-" .. video_id
    local body, status = http.get("https://archive.org/metadata/youtube-" .. video_id, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 or not body:find('"files"') then
        ludo.logError("AltCensored: archive.org mirror not found for " .. video_id
            .. " (HTTP " .. tostring(status) .. ")")
        return
    end

    if ludo.addURL and ludo.addURL(item) then
        ludo.logSuccess("AltCensored: queued " .. item)
    else
        ludo.logError("AltCensored: could not queue " .. item)
    end
end

return plugin
