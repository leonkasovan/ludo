-- chilloutzone.lua
--
-- Ludo plugin for chilloutzone.net.
-- Ported from yt-dlp chilloutzone.py (ChilloutzoneIE).
--
-- The page embeds a base64-encoded JSON blob:
--     var cozVidData = "<base64>";
-- The decoded object carries either a native mediaUrl, or a pointer to an
-- external host (YouTube / Vimeo) that is re-queued for the matching plugin.

local plugin = { name = "Chilloutzone", version = "20261206", creator = "Ludo" }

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

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "chilloutzone.net" and host ~= "www.chilloutzone.net" then
        return false
    end
    return url:match("^https?://[^/]+/video/[%w%-]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/video/([%w%-]+)")
    if not video_id then
        ludo.logError("Chilloutzone: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("Chilloutzone: fetching " .. video_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Chilloutzone: page HTTP " .. tostring(status))
        return
    end

    local b64 = body:match('var%s+cozVidData%s*=%s*"([^"]+)"')
    if not b64 then
        ludo.logError("Chilloutzone: could not find cozVidData on the page")
        return
    end

    local decoded = http.base64_decode(b64)
    if not decoded or decoded == "" then
        ludo.logError("Chilloutzone: could not base64-decode cozVidData")
        return
    end

    local ok, info = pcall(json.decode, decoded)
    if not ok or type(info) ~= "table" then
        ludo.logError("Chilloutzone: could not parse the decoded video data")
        return
    end

    -- A native host takes priority, but Ludo cannot resolve either one:
    -- the youtube plugin accepts music.youtube.com only, and there is no
    -- vimeo plugin. Queueing would report success for a URL that silently
    -- falls through, so the embed is reported as unsupported instead.
    local native_platform = info.nativePlatform
    if native_platform and info.sourcePriority == "native" then
        local native_id = info.nativeVideoId
        if native_id then
            if native_platform == "youtube" then
                ludo.logError("Chilloutzone: this clip is hosted on YouTube ("
                    .. tostring(native_id) .. "), which Ludo's youtube plugin "
                    .. "cannot resolve (it accepts music.youtube.com only)")
                return
            elseif native_platform == "vimeo" then
                ludo.logError("Chilloutzone: this clip is hosted on Vimeo ("
                    .. tostring(native_id) .. "), and Ludo has no Vimeo plugin")
                return
            end
        end
    end

    local video_url = info.mediaUrl
    if type(video_url) ~= "string" or not video_url:match("^https?://") then
        ludo.logError("Chilloutzone: no native media URL for " .. video_id)
        return
    end

    local title = html_unescape(info.title) or ("chilloutzone " .. video_id)
    ludo.logInfo("Chilloutzone: \"" .. tostring(title) .. "\""
        .. (type(info.videoLength) == "number" and (" (" .. info.videoLength .. "s)") or ""))

    local ext = video_url:match("%.(%w+)$") or "mp4"
    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = url })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Chilloutzone: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Chilloutzone: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Chilloutzone: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
