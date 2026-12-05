-- amara.lua
--
-- Ludo plugin for amara.org (video subtitling platform).
-- Ported from yt-dlp amara.py (AmaraIE).
--
-- Amara hosts no media: a public JSON API returns the underlying video URL,
-- which is almost always a YouTube or Vimeo link. yt-dlp delegates to those
-- extractors; this plugin re-queues the URL so the matching Ludo plugin runs.
--
-- The API also returns subtitle tracks. Ludo cannot attach subtitles to a
-- queued download, so they are not fetched.

local plugin = { name = "Amara", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "amara.org" and host ~= "www.amara.org" then return false end
    return url:match("^https?://[^/]+/videos/%w+") ~= nil
        or url:match("^https?://[^/]+/%w+/videos/%w+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/videos/(%w+)")
    if not video_id then
        ludo.logError("Amara: could not extract video id from " .. url)
        return
    end

    ludo.logInfo("Amara: fetching " .. video_id)

    local body, status = http.get(
        "https://amara.org/api/videos/" .. video_id .. "/?format=json", {
            user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
            headers = { Accept = "application/json" },
        })
    if status ~= 200 then
        ludo.logError("Amara: API HTTP " .. tostring(status))
        return
    end

    local ok, meta = pcall(json.decode, body)
    if not ok or type(meta) ~= "table" then
        ludo.logError("Amara: could not parse API response")
        return
    end

    local video_url = type(meta.all_urls) == "table" and meta.all_urls[1] or nil
    if type(video_url) ~= "string" or not video_url:match("^https?://") then
        ludo.logError("Amara: no source URL in the API response")
        return
    end

    ludo.logInfo("Amara: \"" .. tostring(meta.title or video_id) .. "\"")
    ludo.logInfo("Amara: source → " .. video_url)

    -- The source is normally YouTube or Vimeo; hand it to that plugin.
    if ludo.addURL and ludo.addURL(video_url) then
        ludo.logSuccess("Amara: queued " .. video_url)
    else
        ludo.logError("Amara: could not queue " .. video_url)
    end
end

return plugin
