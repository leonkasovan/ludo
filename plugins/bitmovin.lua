-- bitmovin.lua
--
-- Ludo plugin for Bitmovin Streams embeds.
-- Ported from yt-dlp bitmovin.py (BitmovinIE).
--
-- https://streams.bitmovin.com/<id>[/embed|/share]
-- A public config endpoint carries everything:
--     https://streams.bitmovin.com/<id>/config  →  { sources: { hls, title, poster } }

local plugin = { name = "Bitmovin Streams", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "streams.bitmovin.com" then return false end
    return url:match("^https?://streams%.bitmovin%.com/([%w]+)") ~= nil
end

function plugin.process(url)
    local video_id = url:match("^https?://streams%.bitmovin%.com/([%w]+)")
    if not video_id then
        ludo.logError("Bitmovin: could not extract the stream id from " .. url)
        return
    end

    ludo.logInfo("Bitmovin: fetching config for " .. video_id)

    local body, status = http.get("https://streams.bitmovin.com/" .. video_id .. "/config", {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json", Referer = url },
    })
    if status ~= 200 then
        ludo.logError("Bitmovin: config HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("Bitmovin: could not parse the config response")
        return
    end

    local sources = data.sources
    if type(sources) ~= "table" or type(sources.hls) ~= "string" then
        ludo.logError("Bitmovin: no HLS source in the config")
        return
    end

    local title = sources.title or ("Bitmovin " .. video_id)
    ludo.logInfo("Bitmovin: \"" .. tostring(title) .. "\"")

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok_dl, result = m3u8.download(sources.hls, ludo.getOutputDirectory(), fname,
        { Referer = "https://streams.bitmovin.com/" })
    if ok_dl then
        ludo.logSuccess("Bitmovin: saved → " .. tostring(result or fname))
    else
        ludo.logError("Bitmovin: HLS download failed: " .. tostring(result))
    end
end

return plugin
