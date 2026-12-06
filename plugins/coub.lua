-- coub.lua
--
-- Ludo plugin for Coub loop videos.
-- Ported from yt-dlp coub.py (CoubIE).
--
--   http://coub.com/api/v2/coubs/<id>.json
--     → { title, file_versions: { html5: { video: {...}, audio: {...} },
--                                 iphone: { url }, mobile: { audio_url } }, … }
--
-- A Coub is a silent video loop plus a separate audio track. Ludo cannot mux,
-- so the html5 video rendition is downloaded on its own and the user is told
-- the audio exists alongside it.

local plugin = { name = "Coub", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Extract the coub id from any accepted URL shape:
--   coub:5u5n1
--   coub.com/view/5u5n1, /embed/, /coubs/
--   c-cdn.coub.com/fb-player.swf?…&coubID=5u5n1
-- Lua patterns have no alternation or non-capturing groups, so each shape is
-- a separate anchored match.
local function extract_id(url)
    local id = url:match("^coub:(%w+)$")
    if id then return id end

    local path = url:match("^https?://[^/]*coub%.com/(.*)$")
    if path then
        id = path:match("^view/(%w+)")
            or path:match("^embed/(%w+)")
            or path:match("^coubs/(%w+)")
        if id then return id end
    end

    return url:match("[?&]coubID=([%w]+)")
        or url:match("[?&]coubid=([%w]+)")
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    return extract_id(url) ~= nil
end

function plugin.process(url)
    local video_id = extract_id(url)
    if not video_id then
        ludo.logError("Coub: could not extract the coub id from " .. url)
        return
    end

    ludo.logInfo("Coub: fetching " .. video_id)

    -- The API answers on https; the old http:// form 308-redirects here.
    local api = "https://coub.com/api/v2/coubs/" .. video_id .. ".json"
    local body, status = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json", Referer = "https://coub.com/" },
    })
    if status ~= 200 then
        ludo.logError("Coub: API HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("Coub: could not parse the API response")
        return
    end
    if data.error then
        ludo.logError("Coub: " .. tostring(data.error))
        return
    end

    local title = data.title or ("coub_" .. video_id)
    ludo.logInfo("Coub: \"" .. tostring(title) .. "\""
        .. (type(data.duration) == "number" and
            (" (" .. string.format("%.1f", data.duration) .. "s)") or ""))

    local fv = type(data.file_versions) == "table" and data.file_versions or {}

    -- Highest-quality html5 video rendition, with the iphone file as fallback.
    local best_url, best_quality
    local html5 = type(fv.html5) == "table" and fv.html5.video
    if type(html5) == "table" then
        local rank = { low = 1, med = 2, high = 3, higher = 4 }
        for quality, item in pairs(html5) do
            if type(item) == "table" and type(item.url) == "string" then
                local score = rank[quality] or 0
                if not best_url or score > best_quality then
                    best_url, best_quality = item.url, score
                end
            end
        end
    end
    if not best_url and type(fv.iphone) == "table" then
        local u = fv.iphone.url
        if type(u) == "string" and u:match("^https?://") then best_url = u end
    end

    if not best_url then
        ludo.logError("Coub: no video rendition in the API response")
        return
    end

    -- The loop is silent; the audio is a separate file. Say so once.
    if html5 and type(fv.html5) == "table" and type(fv.html5.audio) == "table" then
        ludo.logInfo("Coub: this loop carries separate audio, which Ludo cannot "
            .. "mux into the video; the silent video is downloaded")
    end

    local ext = best_url:match("%.(%w+)$") or "mp4"
    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        best_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://coub.com/" })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Coub: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Coub: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Coub: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
