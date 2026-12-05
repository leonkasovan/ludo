-- arnes.lua
--
-- Ludo plugin for Arnes Video (video.arnes.si).
-- Ported from yt-dlp arnes.py (ArnesIE).
--
-- A single public JSON API carries the title and every media rendition:
--   https://video.arnes.si/api/public/video/<id>  →  { data: { title, media[], ... } }
-- Each rendition's `url` is site-relative, so it is prefixed with the base URL.

local plugin = { name = "Arnes Video", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local BASE_URL = "https://video.arnes.si"
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "video.arnes.si" then return false end
    -- watch / embed / api forms, all followed by a 12-character id
    return url:match("^https?://video%.arnes%.si/watch/[%w]+") ~= nil
        or url:match("^https?://video%.arnes%.si/embed/[%w]+") ~= nil
        or url:match("^https?://video%.arnes%.si/[a-z]+/watch/[%w]+") ~= nil
        or url:match("^https?://video%.arnes%.si/api/asset/[%w]+") ~= nil
        or url:match("^https?://video%.arnes%.si/api/public/video/[%w]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/([%w]+)/?$") or url:match("/([%w]+)[?#]")
    if not video_id then
        ludo.logError("Arnes: could not extract video id from " .. url)
        return
    end

    ludo.logInfo("Arnes: fetching " .. video_id)

    local body, status = http.get(BASE_URL .. "/api/public/video/" .. video_id, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Arnes: API HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" or type(data.data) ~= "table" then
        ludo.logError("Arnes: could not parse API response")
        return
    end

    local video = data.data
    local title = video.title or ("Arnes " .. video_id)
    ludo.logInfo("Arnes: \"" .. tostring(title) .. "\"")
    if video.author or video.duration then
        ludo.logInfo("Arnes: "
            .. (video.author and ("by " .. tostring(video.author) .. " ") or "")
            .. (video.duration and ("(" .. tostring(math.floor((tonumber(video.duration) or 0) / 1000)) .. "s)") or ""))
    end

    -- Collect renditions; prefer the largest resolution.
    local formats = {}
    for _, media in ipairs(video.media or {}) do
        if type(media) == "table" and type(media.url) == "string" and media.url ~= "" then
            local media_url = media.url
            if not media_url:match("^https?://") then
                media_url = BASE_URL .. (media_url:sub(1, 1) == "/" and "" or "/") .. media_url
            end
            local ext = media_url:match("%.([%w]+)$") or "mp4"
            formats[#formats + 1] = {
                url = media_url,
                ext = ext,
                height = tonumber(media.height) or 0,
                width = tonumber(media.width) or 0,
                format = media.formatTranslation or media.format,
            }
        end
    end

    if #formats == 0 then
        ludo.logError("Arnes: no media renditions in API response")
        return
    end

    table.sort(formats, function(a, b)
        if a.height ~= b.height then return a.height > b.height end
        return a.width > b.width
    end)
    local best = formats[1]

    ludo.logInfo("Arnes: selected " .. tostring(best.height > 0 and (best.height .. "p") or best.ext)
        .. (best.format and (" (" .. tostring(best.format) .. ")") or ""))

    local fname = safe_name(title) .. "." .. best.ext
    local id, dl_status, output = ludo.newDownload(
        best.url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = BASE_URL .. "/" })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Arnes: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Arnes: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Arnes: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
