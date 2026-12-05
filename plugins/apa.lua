-- apa.lua
--
-- Ludo plugin for APA (Austria Presse Agentur) video embeds.
-- Ported from yt-dlp apa.py (APAIE).
--
-- The embed URL (https://<site>.apa.at/embed/<uuid>) is rewritten to the
-- player page, which embeds a plain JavaScript settings object:
--     title: "...", description: "...", poster: "...", hls: "...", progressive: "..."
-- There is no API. If the player exposes a JWPlatform media id instead of
-- direct URLs, uploading is left to Ludo (no jwplatform plugin), so that case
-- is reported rather than silently dropped.

local plugin = { name = "APA", version = "20261205", creator = "Ludo" }

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Read `field: "value"` / `field: 'value'` out of the player settings blob.
local function field_value(webpage, field)
    local v = webpage:match('["\']?' .. field .. '["\']?%s*:%s*"([^"]*)"')
        or webpage:match("[\"']?" .. field .. "[\"']?%s*:%s*'([^']*)'")
    return v
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    -- /embed/<uuid> on any *.apa.at host
    return url:match("^https?://[^/]+%.apa%.at/embed/[%da-fA-F%-]+") ~= nil
end

function plugin.process(url)
    local base_url, video_id = url:match("^(https?://[^/]+%.apa%.at)/embed/([%da-fA-F%-]+)")
    if not base_url or not video_id then
        ludo.logError("APA: could not parse the embed URL " .. url)
        return
    end

    ludo.logInfo("APA: fetching player for " .. video_id)

    local body, status = http.get(base_url .. "/player/" .. video_id, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Referer = url },
    })
    if status ~= 200 then
        ludo.logError("APA: player page HTTP " .. tostring(status))
        return
    end

    -- JWPlatform-hosted embeds carry only a media id; without a jwplatform
    -- plugin there is nothing to resolve here.
    local jw_id = body:match('media[iI]d%s*:%s*["\']([A-Za-z0-9]+)["\']')
    if jw_id then
        ludo.logError("APA: this video is hosted on JWPlatform (media id "
            .. jw_id .. "), which Ludo cannot resolve")
        return
    end

    local title = field_value(body, "title") or video_id
    local hls_url = field_value(body, "hls")
    local progressive_url = field_value(body, "progressive")

    ludo.logInfo("APA: \"" .. tostring(title) .. "\"")

    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"

    -- Progressive MP4 is directly downloadable; HLS goes through m3u8.
    if progressive_url and progressive_url:match("^https?://") then
        local _, dl_status, output = ludo.newDownload(
            progressive_url, outdir, ludo.DOWNLOAD_NOW, fname,
            { Referer = base_url .. "/" })
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("APA: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("APA: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("APA: preflight HTTP " .. tostring(dl_status))
        end
        return
    end

    if hls_url and hls_url:match("^https?://") and hls_url:match("%.m3u8") then
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok, result = m3u8.download(hls_url, outdir, fname,
            { Referer = base_url .. "/" })
        if ok then
            ludo.logSuccess("APA: saved → " .. tostring(result or fname))
        else
            ludo.logError("APA: HLS download failed: " .. tostring(result))
        end
        return
    end

    ludo.logError("APA: no playable source (hls/progressive) found in the player page")
end

return plugin
