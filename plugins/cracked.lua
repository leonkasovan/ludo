-- cracked.lua
--
-- Ludo plugin for Cracked.com videos.
-- Ported from yt-dlp cracked.py (CrackedIE).
--
-- The page exposes the media directly as `var CK_vidSrc = "<url>"` (or a
-- <video src>). Some articles embed YouTube instead, which is re-queued for
-- the youtube plugin.

local plugin = { name = "Cracked", version = "20261206", creator = "Ludo" }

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
    if host ~= "cracked.com" and host ~= "www.cracked.com" then return false end
    return url:match("^https?://[^/]+/video_%d+_") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/video_(%d+)_")
    if not video_id then
        ludo.logError("Cracked: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("Cracked: fetching " .. video_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Cracked: page HTTP " .. tostring(status))
        return
    end

    -- Some articles embed YouTube instead of hosting the clip. Ludo's youtube
    -- plugin only accepts music.youtube.com watch URLs, so an ordinary
    -- article embed cannot be resolved here — say so instead of queueing a
    -- URL that would silently fall through.
    local yt = body:match("youtube%.com/embed/([%w_-]+)")
        or body:match("youtube%-nocookie%.com/embed/([%w_-]+)")
        or body:match("youtube%.com/watch%?v=([%w_-]+)")
    local has_direct = body:match('var%s+CK_vidSrc%s*=%s*"([^"]+)"')
        or body:match('<video%s+src="([^"]+)"')
    if yt and not has_direct then
        ludo.logError("Cracked: this article only embeds YouTube (video "
            .. yt .. "), which Ludo's youtube plugin cannot resolve "
            .. "(it accepts music.youtube.com only)")
        return
    end

    local video_url = has_direct
    if not video_url or not video_url:match("^https?://") then
        ludo.logError("Cracked: could not find a video URL on the page")
        return
    end

    local title = html_unescape(
        body:match('property="?og:title"?%s+content="([^"]+)"')
        or body:match('class="?title"?>([^<]+)'))
        or ("cracked " .. video_id)
    ludo.logInfo("Cracked: \"" .. tostring(title) .. "\"")

    local ext = video_url:match("%.(%w+)$") or "mp4"
    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = url })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Cracked: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Cracked: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Cracked: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
