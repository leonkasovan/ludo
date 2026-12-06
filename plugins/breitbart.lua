-- breitbart.lua
--
-- Ludo plugin for Breitbart video pages.
-- Ported from yt-dlp breitbart.py (BreitBartIE).
--
-- The video id in the URL is a JWPlayer media id, so the manifest is public:
--     https://cdn.jwplayer.com/manifests/<id>.m3u8
-- No scraping is needed beyond the page's og: metadata.

local plugin = { name = "Breitbart", version = "20261206", creator = "Ludo" }

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&#x27;", "'")
        :gsub("&apos;", "'"))
end

-- Read a <meta property=NAME content=VALUE> in either attribute order.
local function og_value(html, prop)
    local v = html:match('<meta[^>]-property="' .. prop .. '"[^>]-content="([^"]*)"')
        or html:match('<meta[^>]-content="([^"]*)"[^>]-property="' .. prop .. '"')
    return html_unescape(v)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "breitbart.com" and host ~= "www.breitbart.com" then return false end
    return url:match("^https?://[^/]+/videos/v/[^/?#]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/videos/v/([^/?#]+)")
    if not video_id then
        ludo.logError("Breitbart: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("Breitbart: fetching " .. video_id)

    local title = "Breitbart " .. video_id
    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status == 200 then
        local og_title = og_value(body, "og:title")
        if og_title and og_title ~= "" then title = og_title end
        local desc = og_value(body, "og:description")
        ludo.logInfo("Breitbart: \"" .. title .. "\""
            .. (desc and (" — " .. desc:sub(1, 100)) or ""))
    else
        ludo.logInfo("Breitbart: page HTTP " .. tostring(status)
            .. "; using the public JWPlayer manifest directly")
    end

    -- The id is a JWPlayer media id: the manifest URL is deterministic.
    local manifest = "https://cdn.jwplayer.com/manifests/" .. video_id .. ".m3u8"
    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok, result = m3u8.download(manifest, ludo.getOutputDirectory(), fname,
        { Referer = "https://www.breitbart.com/" })
    if ok then
        ludo.logSuccess("Breitbart: saved → " .. tostring(result or fname))
    else
        ludo.logError("Breitbart: HLS download failed: " .. tostring(result))
    end
end

return plugin
