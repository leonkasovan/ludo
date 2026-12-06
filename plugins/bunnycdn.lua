-- bunnycdn.lua
--
-- Ludo plugin for Bunny Stream (BunnyCDN) player embeds.
-- Ported from yt-dlp bunnycdn.py (BunnyCdnIE).
--
-- https://iframe.mediadelivery.net/embed/<library>/<video>  (or /play/, player.)
--
-- The embed page is plain HTML: an HTML5 <video>/<source> set plus optional
-- `originalUrl` and a MediaCage HLS stream. Upstream's activation/ping dance
-- is only needed for MediaCage streams, which are skipped here and reported.
--
-- A Referer is required by some libraries; the embed URL itself is sent.

local plugin = { name = "Bunny Stream", version = "20261206", creator = "Ludo" }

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
        :gsub("&#x2F;", "/"):gsub("\\/", "/"))
end

-- Value of a named attribute inside one tag string.
local function tag_attr(tag, name)
    local v = tag:match(name .. '%s*=%s*"([^"]*)"')
        or tag:match(name .. "%s*=%s*'([^']*)'")
    return html_unescape(v)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "iframe.mediadelivery.net" and host ~= "player.mediadelivery.net"
        and host ~= "video.bunnycdn.com" then
        return false
    end
    -- /embed/<library>/<video> or /play/<library>/<video>
    return url:match("^https?://[^/]+/embed/%d+/[%da-fA-F%-]+") ~= nil
        or url:match("^https?://[^/]+/play/%d+/[%da-fA-F%-]+") ~= nil
end

function plugin.process(url)
    local library_id, video_id = url:match("/(%d+)/([%da-fA-F%-]+)")
    if not library_id or not video_id then
        ludo.logError("Bunny: could not parse the embed URL " .. url)
        return
    end

    -- Always fetch the canonical embed path, carrying any token params over.
    local query = url:match("%?([^#]*)")
    local embed = "https://iframe.mediadelivery.net/embed/" .. library_id .. "/" .. video_id
    if query then embed = embed .. "?" .. query end

    ludo.logInfo("Bunny: fetching " .. video_id)

    local body, status = http.get(embed, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Referer = "https://iframe.mediadelivery.net/" },
    })
    if status ~= 200 then
        ludo.logError("Bunny: embed HTTP " .. tostring(status)
            .. " (a Referer may be required for this library)")
        return
    end

    local title = html_unescape(body:match("<title[^>]*>([^<]+)</title>"))
    if title == "403" then
        ludo.logError("Bunny: access denied — this library requires a Referer header")
        return
    elseif title == "404" then
        ludo.logError("Bunny: video " .. video_id .. " does not exist")
        return
    end

    -- Title/poster live in the player element attributes.
    local video_tag = body:match("<video[^>]+>")
    local plyr_cfg = video_tag and tag_attr(video_tag, "data%-plyr%-config")
    if plyr_cfg then
        local ok, cfg = pcall(json.decode, plyr_cfg)
        if ok and type(cfg) == "table" and type(cfg.title) == "string" and cfg.title ~= "" then
            title = cfg.title
        end
    end
    if not title or title == "" then
        local h1 = body:match("<h1[^>]*>([^<]+)</h1>")
        title = html_unescape(h1) or ("bunny_" .. video_id)
    end
    ludo.logInfo("Bunny: \"" .. tostring(title) .. "\"")

    local headers = { Referer = embed }
    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"

    -- 1. A progressive <source> list is the simplest case.
    local sources = {}
    for src in body:gmatch("<source[^>]+>") do
        local u = tag_attr(src, "src")
        if u and u:match("^https?://") then sources[#sources + 1] = u end
    end

    -- 2. originalUrl: the untouched upload (may 403 for token-gated videos).
    local original = body:match('originalUrl%s*=%s*["\']([^"\']+)["\']')

    if original then
        local _, head_status = http.head(original, {
            user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
            headers = headers,
        })
        if head_status == 200 or head_status == 206 then
            local id, dl_status, output = ludo.newDownload(
                original, outdir, ludo.DOWNLOAD_NOW, fname, headers)
            if dl_status == 200 or dl_status == 206 or dl_status == 0 then
                ludo.logSuccess("Bunny: queued original → " .. tostring(output or fname))
            elseif dl_status == 403 then
                ludo.logSuccess("Bunny: queued original (HEAD blocked) → " .. tostring(output or fname))
            else
                ludo.logError("Bunny: preflight HTTP " .. tostring(dl_status))
            end
            return id
        end
        ludo.logInfo("Bunny: original not publicly accessible, falling back to the player source")
    end

    if #sources > 0 then
        local src = sources[1]
        if src:match("%.m3u8") then
            local m3u8 = dofile("plugins/m3u8.lua")
            local ok_dl, result = m3u8.download(src, outdir, fname, headers)
            if ok_dl then
                ludo.logSuccess("Bunny: saved → " .. tostring(result or fname))
            else
                ludo.logError("Bunny: HLS download failed: " .. tostring(result))
            end
            return
        end
        local id, dl_status, output = ludo.newDownload(
            src, outdir, ludo.DOWNLOAD_NOW, fname, headers)
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("Bunny: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("Bunny: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("Bunny: preflight HTTP " .. tostring(dl_status))
        end
        return id
    end

    -- 3. MediaCage streams need an activation handshake before the manifest
    --    serves segments; without it the playlist is empty.
    if body:find("/activate", 1, true) and body:find("setAttribute", 1, true) then
        ludo.logError("Bunny: this video uses a MediaCage stream that needs "
            .. "activation+pings, which Ludo does not implement")
        return
    end

    ludo.logError("Bunny: no playable source found in the embed page")
end

return plugin
