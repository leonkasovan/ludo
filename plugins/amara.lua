-- amara.lua
--
-- Ludo plugin for amara.org (video subtitling platform).
-- Ported from yt-dlp amara.py (AmaraIE).
--
-- Amara hosts no media of its own: a public JSON API returns the underlying
-- video URL. Upstream hands that URL to YoutubeIE/VimeoIE when one is
-- `suitable`, otherwise it treats the URL as the media itself. This plugin
-- mirrors that split — a resolvable YouTube Music link is re-queued, a plain
-- YouTube/Vimeo link is reported as unsupported, and anything else is
-- downloaded directly.
--
-- The API also returns subtitle tracks. Ludo cannot attach subtitles to a
-- queued download, so they are not fetched.

local plugin = { name = "Amara", version = "20261206", creator = "Ludo" }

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

    -- Upstream hands the URL to YoutubeIE/VimeoIE when one is `suitable`,
    -- otherwise it *is* the media and is returned directly. Mirror that:
    --   youtube (music host, /watch, 11-char id) → delegate
    --   any other youtube / vimeo               → unsupported (no plugin)
    --   anything else                           → direct download
    local host = (video_url:match("^https?://([^/]+)/") or ""):lower()

    local is_youtube = host == "youtube.com" or host == "www.youtube.com"
        or host == "m.youtube.com" or host == "music.youtube.com"
        or host == "www.music.youtube.com" or host == "youtu.be"

    if is_youtube then
        -- Matches plugins/youtube.lua's accept conditions exactly.
        local playable = (host == "music.youtube.com" or host == "www.music.youtube.com")
            and video_url:match("^https?://[^/]+/watch/?[?#]") ~= nil
            and video_url:match("[?&]v=([%w_-]+)") ~= nil
            and #(video_url:match("[?&]v=([%w_%-]+)") or "") == 11

        if playable then
            if ludo.addURL and ludo.addURL(video_url) then
                ludo.logSuccess("Amara: queued YouTube Music source " .. video_url)
            else
                ludo.logError("Amara: could not queue " .. video_url)
            end
        else
            ludo.logError("Amara: this video is hosted on " .. host
                .. ", which Ludo's youtube plugin cannot resolve "
                .. "(it accepts music.youtube.com/watch only)")
        end
        return
    end

    if host == "vimeo.com" or host == "www.vimeo.com" or host == "player.vimeo.com" then
        ludo.logError("Amara: this video is hosted on " .. host
            .. ", and Ludo has no Vimeo plugin")
        return
    end

    -- Not a known embed host: the API URL is the media itself. Take the
    -- extension from the path only, so a query string cannot spoof it.
    local path = video_url:match("^https?://[^?#]+") or video_url
    local ext = path:match("%.([%w]+)$") or "mp4"
    local fname = safe_name(meta.title or ("amara_" .. video_id)) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://amara.org/" })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Amara: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Amara: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Amara: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
