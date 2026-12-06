-- caltrans.lua
-- Ludo plugin for Caltrans CCTV highway cameras (live HLS).
-- Ported from yt-dlp caltrans.py (CaltransIE).
--
--   https://<host>.ca.gov/vm/loc/<district>/<id>.htm
--   → an inline script declares routePlace / locationName / videoStreamURL,
--     where videoStreamURL is a live m3u8 playlist.

local plugin = { name = "Caltrans CCTV", version = "20261206", creator = "Ludo" }

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if not host:match("%.ca%.gov$") then return false end
    return url:match("^https?://[^/]+/vm/loc/[^/]+/[%w_]+%.htm") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/vm/loc/[^/]+/([%w_]+)%.htm")
    if not video_id then
        ludo.logError("Caltrans: could not extract the camera id from " .. url)
        return
    end

    ludo.logInfo("Caltrans: fetching camera " .. video_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Caltrans: page HTTP " .. tostring(status))
        return
    end

    -- The variables live inside a <script> that also mentions the m3u8.
    -- Scan each script body in turn: a greedy [^<]+ would swallow the
    -- assignments and leave only the tail after the first match.
    local script
    for body_text in body:gmatch("<script[^>]*>(.-)</script>") do
        if body_text:find("%.m3u8", 1, false) then
            script = body_text
            break
        end
    end
    if not script then
        ludo.logError("Caltrans: could not find the camera script block")
        return
    end

    local route_place = script:match('routePlace%s*=%s*"([^"]*)"')
    local location_name = script:match('locationName%s*=%s*"([^"]*)"')
    local video_stream = script:match('videoStreamURL%s*=%s*"([^"]*)"')

    if not video_stream then
        ludo.logError("Caltrans: no videoStreamURL for camera " .. video_id)
        return
    end

    local title = video_id
    if route_place or location_name then
        title = table.concat({ route_place or "", location_name or "" }, " : ")
        title = title:gsub("^%s*:%s*", ""):gsub("%s*:%s*$", ""):gsub("%s+", " ")
        if title == "" then title = video_id end
    end
    ludo.logInfo("Caltrans: \"" .. title .. "\" (live camera)")

    -- This is a snapshot, not a recording: m3u8.download fetches the media
    -- playlist once and saves only the segments that response contains (a
    -- sliding-window playlist indexes just the recent past). Continuous
    -- recording would need playlist polling, which Ludo does not implement.
    ludo.logInfo("Caltrans: saving the current playlist window as a snapshot "
        .. "(live recording is not supported)")

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(route_place and (route_place .. " " .. (location_name or ""))
        or title) .. ".ts"
    local ok, result = m3u8.download(video_stream, ludo.getOutputDirectory(), fname,
        { Referer = url })

    if ok then
        ludo.logSuccess("Caltrans: snapshot saved → " .. tostring(result or fname))
    else
        ludo.logError("Caltrans: HLS download failed: " .. tostring(result))
    end
end

return plugin
