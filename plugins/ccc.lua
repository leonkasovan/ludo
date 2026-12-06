-- ccc.lua
--
-- Ludo plugin for media.ccc.de (Chaos Computer Club conference recordings).
-- Ported from yt-dlp ccc.py (CCCIE).
--
-- Two hops:
--   1. the event page carries the numeric event id in a data-id attribute
--   2. a public JSON endpoint lists every recording rendition
--        https://media.ccc.de/public/events/<id>
--
-- Each recording has a language and a "folder" (h264-sd, h264-hd, mp3, opus…)
-- that identifies the container and codec.

local plugin = { name = "media.ccc.de", version = "20261206", creator = "Ludo" }

local json = json or require("json")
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
        :gsub("&nbsp;", " "))
end

-- Container extension implied by a CCC recording folder name.
local function folder_ext(folder)
    if type(folder) ~= "string" then return "mp4" end
    if folder:find("mp3", 1, true) then return "mp3" end
    if folder:find("opus", 1, true) then return "opus" end
    if folder:find("audio", 1, true) then return "m4a" end
    if folder:find("webm", 1, true) then return "webm" end
    return "mp4"
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "media.ccc.de" and host ~= "www.media.ccc.de" then return false end
    -- /v/<slug> is a talk; /c/<conference> is a playlist and is not ported.
    return url:match("^https?://[^/]+/v/[^/?#]+") ~= nil
end

function plugin.process(url)
    local display_id = url:match("/v/([^/?#]+)")
    if not display_id then
        ludo.logError("media.ccc.de: could not extract the talk id from " .. url)
        return
    end

    -- The fragment (#video / #download) is page state, not part of the request.
    local page_url = url:gsub("#.*$", "")

    ludo.logInfo("media.ccc.de: fetching " .. display_id)

    local body, status = http.get(page_url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("media.ccc.de: page HTTP " .. tostring(status))
        return
    end

    local event_id = body:match('data%-id%s*=%s*["\'](%d+)["\']')
    if not event_id then
        ludo.logError("media.ccc.de: could not find the event id on the page")
        return
    end

    local api = "https://media.ccc.de/public/events/" .. event_id
    local json_body, jstatus = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json" },
    })
    if jstatus ~= 200 then
        ludo.logError("media.ccc.de: event API HTTP " .. tostring(jstatus))
        return
    end

    local ok, data = pcall(json.decode, json_body)
    if not ok or type(data) ~= "table" then
        ludo.logError("media.ccc.de: could not parse the event JSON")
        return
    end

    local title = data.title or display_id
    ludo.logInfo("media.ccc.de: \"" .. tostring(title) .. "\""
        .. (data.conference and (" (" .. tostring(data.conference) .. ")") or ""))

    -- Prefer a video rendition at the highest resolution; fall back to audio.
    local best_video, best_audio
    for _, rec in ipairs(data.recordings or {}) do
        if type(rec) == "table" and type(rec.recording_url) == "string"
            and rec.recording_url:match("^https?://") then
            local folder = tostring(rec.folder or "")
            local height = tonumber(rec.height) or 0
            if folder:find("h264", 1, true) or folder:find("video", 1, true) then
                if not best_video or height > (best_video.height or 0) then
                    best_video = rec
                end
            elseif not best_audio then
                best_audio = rec
            end
        end
    end

    local chosen = best_video or best_audio
    if not chosen then
        ludo.logError("media.ccc.de: no playable recording for event " .. event_id)
        return
    end

    local ext = folder_ext(chosen.folder)
    ludo.logInfo("media.ccc.de: selected "
        .. (chosen.folder and tostring(chosen.folder) or ext)
        .. (chosen.height and (" @" .. tostring(chosen.height) .. "p") or ""))

    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        chosen.recording_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://media.ccc.de/" })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("media.ccc.de: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("media.ccc.de: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("media.ccc.de: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
