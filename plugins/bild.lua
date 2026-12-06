-- bild.lua
--
-- Ludo plugin for Bild.de video clips.
-- Ported from yt-dlp bild.py (BildIE).
--
-- The article page has a JSON sibling: appending `,view=json` before
-- `.bild.html` returns the clip metadata and every source:
--     https://www.bild.de/.../slug-38184146,view=json.bild.html
--     → { title, description, poster, durationSec, clipList[0].srces[] }
-- Sources are progressive MP4 or HLS, tagged by MIME type.

local plugin = { name = "Bild", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    s = s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
         :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'")
         :gsub("&#x27;", "'"):gsub("&nbsp;", " ")
    s = s:gsub("&#(%d+);", function(n)
        n = tonumber(n)
        if n and n < 128 then return string.char(n) end
        return ""
    end)
    return s
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "bild.de" and host ~= "www.bild.de" then return false end
    -- /.../<slug>-<digits>(,auto=true)?.bild.html
    return url:match("^https?://[^/]+/.+%-%d+")
        and url:match("%.bild%.html") ~= nil
end

function plugin.process(url)
    local video_id = url:match("%-(%d+)[^/]*%.bild%.html")
    if not video_id then
        ludo.logError("Bild: could not extract the video id from " .. url)
        return
    end

    -- Build the JSON sibling URL.
    local base = url:match("^(.-)%.bild%.html") or url
    base = base:gsub(",auto=true$", "")
    local api = base .. ",view=json.bild.html"

    ludo.logInfo("Bild: fetching clip " .. video_id)

    local body, status = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json" },
    })
    if status ~= 200 then
        ludo.logError("Bild: JSON endpoint HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("Bild: could not parse the JSON response")
        return
    end

    local title = html_unescape(type(data.title) == "string" and data.title or nil)
    title = title and title:gsub("^%s+", ""):gsub("%s+$", "")
    if not title or title == "" then title = "Bild " .. video_id end
    local description = html_unescape(data.description)
    ludo.logInfo("Bild: \"" .. title .. "\""
        .. (type(data.durationSec) == "number" and (" (" .. data.durationSec .. "s)") or ""))

    -- Collect sources: HLS → m3u8 module, MP4 → direct.
    local clip = type(data.clipList) == "table" and data.clipList[1]
    local srces = clip and type(clip.srces) == "table" and clip.srces or {}

    local mp4_url, hls_url
    for _, src in ipairs(srces) do
        if type(src) == "table" and type(src.src) == "string" then
            if src.type == "application/x-mpegURL" and not hls_url then
                hls_url = src.src
            elseif src.type == "video/mp4" and not mp4_url then
                mp4_url = src.src
            end
        end
    end

    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"

    if mp4_url then
        local id, dl_status, output = ludo.newDownload(
            mp4_url, outdir, ludo.DOWNLOAD_NOW, fname,
            { Referer = "https://www.bild.de/" })
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("Bild: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("Bild: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("Bild: preflight HTTP " .. tostring(dl_status))
        end
        return id
    end

    if hls_url then
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok_dl, result = m3u8.download(hls_url, outdir, fname,
            { Referer = "https://www.bild.de/" })
        if ok_dl then
            ludo.logSuccess("Bild: saved → " .. tostring(result or fname))
        else
            ludo.logError("Bild: HLS download failed: " .. tostring(result))
        end
        return
    end

    ludo.logError("Bild: no MP4 or HLS source in the clip data")
end

return plugin
