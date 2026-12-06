-- cultureunplugged.lua
--
-- Ludo plugin for Culture Unplugged documentaries.
-- Ported from yt-dlp cultureunplugged.py (CultureUnpluggedIE).
--
-- A single public JSON file describes each film:
--     http://www.cultureunplugged.com/movie-data/cu-<id>.json
--     → { url, title, synopsis, producer, duration, views, small_thumb, … }

local plugin = { name = "Culture Unplugged", version = "20261206", creator = "Ludo" }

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
    if host ~= "cultureunplugged.com" and host ~= "www.cultureunplugged.com" then
        return false
    end
    -- /play/<id>[/slug] and /documentary/watch-online/play/<id>[/slug]
    return url:match("/play/%d+") ~= nil
end

function plugin.process(url)
    local video_id, display_id = url:match("/play/(%d+)/?([^/?#]*)")
    if not video_id then
        ludo.logError("CultureUnplugged: could not extract the film id from " .. url)
        return
    end
    if display_id == "" then display_id = video_id end

    ludo.logInfo("CultureUnplugged: fetching " .. video_id)

    local api = "http://www.cultureunplugged.com/movie-data/cu-" .. video_id .. ".json"
    local body, status = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json", Referer = "https://www.cultureunplugged.com/" },
    })
    if status ~= 200 then
        ludo.logError("CultureUnplugged: movie-data HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("CultureUnplugged: could not parse the movie data")
        return
    end

    local video_url = data.url
    if type(video_url) ~= "string" or not video_url:match("^https?://") then
        ludo.logError("CultureUnplugged: no video URL for film " .. video_id)
        return
    end

    local title = data.title or ("film " .. display_id)
    ludo.logInfo("CultureUnplugged: \"" .. tostring(title) .. "\""
        .. (data.producer and (" by " .. tostring(data.producer)) or "")
        .. (type(data.duration) == "number" and (" (" .. data.duration .. "s)") or ""))
    if data.synopsis then
        ludo.logInfo("CultureUnplugged: " .. tostring(data.synopsis):sub(1, 120))
    end

    local ext = video_url:match("%.([%w]+)$") or "mp4"
    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = url })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("CultureUnplugged: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("CultureUnplugged: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("CultureUnplugged: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
