-- berufetv.lua
--
-- Ludo plugin for BerufeTV (web.arbeitsagentur.de) career films.
-- Ported from yt-dlp berufetv.py (BerufeTVIE).
--
-- A public player endpoint returns every rendition:
--     https://d.video-cdn.net/play/player/8YRzUk6pTzmBdrsLe9Y88W/video/<id>
--     → { videoSources: { html: { auto: [...], <key>: [...] } }, videoMetaData }
-- `auto` is an HLS source; other keys are progressive MP4.

local plugin = { name = "BerufeTV", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local PLAYER = "https://d.video-cdn.net/play/player/8YRzUk6pTzmBdrsLe9Y88W/video/"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Metadata endpoint needs an API key; it is a public value the site ships in
-- its own JS, and only enriches the title. Failure is non-fatal.
local METADATA_API = "https://rest.arbeitsagentur.de/infosysbub/berufetv/pc/v1/film-metadata"
local METADATA_KEY = "79089773-4892-4386-86e6-e8503669f426"

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "web.arbeitsagentur.de" and host ~= "www.web.arbeitsagentur.de" then
        return false
    end
    return url:match("^https?://[^/]+/berufetv/.+film;filmId=[%w%-_]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("filmId=([%w%-_]+)")
    if not video_id then
        ludo.logError("BerufeTV: could not extract filmId from " .. url)
        return
    end

    ludo.logInfo("BerufeTV: fetching " .. video_id)

    -- Optional metadata (title/description).
    local meta = {}
    local mbody, mstatus = http.get(METADATA_API, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { ["X-API-Key"] = METADATA_KEY, Accept = "application/json" },
    })
    if mstatus == 200 then
        local ok, data = pcall(json.decode, mbody)
        if ok and type(data) == "table" and type(data.metadaten) == "table" then
            for _, m in ipairs(data.metadaten) do
                if type(m) == "table" and m.miId == video_id then
                    meta = m
                    break
                end
            end
        end
    else
        ludo.logInfo("BerufeTV: metadata HTTP " .. tostring(mstatus) .. ", continuing")
    end

    local body, status = http.get(PLAYER .. video_id, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Referer = "https://web.arbeitsagentur.de/", Accept = "application/json" },
    })
    if status ~= 200 then
        ludo.logError("BerufeTV: player HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("BerufeTV: could not parse the player response")
        return
    end

    local html_sources = data.videoSources and data.videoSources.html
    if type(html_sources) ~= "table" then
        ludo.logError("BerufeTV: no videoSources in the player response")
        return
    end

    local title = meta.titel
        or (type(data.videoMetaData) == "table" and data.videoMetaData.title)
        or ("BerufeTV " .. video_id)
    ludo.logInfo("BerufeTV: \"" .. tostring(title) .. "\""
        .. (meta.beschreibung and (" — " .. tostring(meta.beschreibung):sub(1, 100)) or ""))

    -- Progressive renditions first (a plain MP4 is the safest download), then
    -- the `auto` HLS source.
    local mp4_url
    for key, list in pairs(html_sources) do
        if key ~= "auto" and type(list) == "table" and type(list[1]) == "table" then
            local src = list[1].source
            if type(src) == "string" and src:match("^https?://") then
                mp4_url = src
                break
            end
        end
    end

    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"
    local hdrs = { Referer = "https://web.arbeitsagentur.de/" }

    if mp4_url then
        local id, dl_status, output = ludo.newDownload(
            mp4_url, outdir, ludo.DOWNLOAD_NOW, fname, hdrs)
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("BerufeTV: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("BerufeTV: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("BerufeTV: preflight HTTP " .. tostring(dl_status))
        end
        return id
    end

    local auto = html_sources.auto
    local hls_url = type(auto) == "table" and type(auto[1]) == "table" and auto[1].source
    if type(hls_url) == "string" and hls_url:match("^https?://") then
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok_dl, result = m3u8.download(hls_url, outdir, fname, hdrs)
        if ok_dl then
            ludo.logSuccess("BerufeTV: saved → " .. tostring(result or fname))
        else
            ludo.logError("BerufeTV: HLS download failed: " .. tostring(result))
        end
        return
    end

    ludo.logError("BerufeTV: no playable source for film " .. video_id)
end

return plugin
