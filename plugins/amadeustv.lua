-- amadeustv.lua
--
-- Ludo plugin for Amadeus TV (amadeus.tv).
-- Ported from yt-dlp amadeustv.py (AmadeusTVIE).
--
-- Two steps:
--   1. The library page carries a Nuxt payload whose `item.video` field is the
--      Tencent VOD file id.
--   2. Tencent's public playinfo API resolves that id to every rendition:
--      http://playvideo.qcloud.com/getplayinfo/v2/1253584441/<video id>
--
-- QCloud may also answer 404 with a `pm2.5` style error; that is reported.

local plugin = { name = "Amadeus TV", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local QC_APP_ID = "1253584441"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Find `item.video` inside the Nuxt payload. The payload is a JS assignment
-- (window.__NUXT__ = ...), and `video` is a bare string field, so a direct
-- pattern over the raw page is both simpler and more robust than decoding it.
local function extract_video_id(html)
    -- Prefer the item block: "item":{...,"video":"<id>",...}
    local item = html:match('["\']item["\']%s*:%s*{')
    if item then
        local from = html:find('["\']item["\']%s*:%s*{')
        local window = html:sub(from, from + 4000)
        local vid = window:match('["\']video["\']%s*:%s*["\']([%w%-]+)["\']')
        if vid then return vid end
    end
    -- Fallback: any 16-20 digit-ish qcloud file id near "video"
    return html:match('["\']video["\']%s*:%s*["\'](%d+)["\']')
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "amadeus.tv" and host ~= "www.amadeus.tv" then return false end
    return url:match("^https?://[^/]+/library/[%da-fA-F]+") ~= nil
end

function plugin.process(url)
    local display_id = url:match("/library/([%da-fA-F]+)")
    if not display_id then
        ludo.logError("AmadeusTV: could not extract library id from " .. url)
        return
    end

    ludo.logInfo("AmadeusTV: fetching " .. display_id)

    local page, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("AmadeusTV: page HTTP " .. tostring(status))
        return
    end

    local video_id = extract_video_id(page)
    if not video_id then
        ludo.logError("AmadeusTV: could not find the Tencent video id on the page")
        return
    end
    ludo.logInfo("AmadeusTV: video id " .. video_id)

    local api = "http://playvideo.qcloud.com/getplayinfo/v2/" .. QC_APP_ID .. "/" .. video_id
    local body, api_status = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Referer = "http://www.amadeus.tv/" },
    })
    if api_status ~= 200 then
        ludo.logError("AmadeusTV: playinfo API HTTP " .. tostring(api_status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("AmadeusTV: could not parse the playinfo response")
        return
    end
    if data.code and tonumber(data.code) ~= 0 then
        ludo.logError("AmadeusTV: playinfo error "
            .. tostring(data.code) .. " " .. tostring(data.message or ""))
        return
    end

    local info = data.videoInfo or {}
    local basic = info.basicInfo or {}
    local title = basic.name or ("AmadeusTV " .. display_id)
    ludo.logInfo("AmadeusTV: \"" .. tostring(title) .. "\"")

    -- Gather renditions from the source video and its transcode list.
    local formats = {}
    local function add(v, definition)
        if type(v) == "table" and type(v.url) == "string" and v.url:match("^https?://") then
            formats[#formats + 1] = {
                url = v.url,
                ext = v.url:match("%.([%w]+)$") or "mp4",
                height = tonumber(v.height) or 0,
                width = tonumber(v.width) or 0,
                definition = definition or v.definition,
            }
        end
    end

    local source = info.sourceVideo
    if type(source) == "table" then
        add(source, "source")
        for _, t in ipairs(source.transcodeList or {}) do add(t) end
    end

    if #formats == 0 then
        ludo.logError("AmadeusTV: no renditions in the playinfo response")
        return
    end

    table.sort(formats, function(a, b)
        if a.height ~= b.height then return a.height > b.height end
        return a.width > b.width
    end)
    local best = formats[1]
    ludo.logInfo("AmadeusTV: selected "
        .. (best.height > 0 and (best.height .. "p") or tostring(best.definition or best.ext)))

    local fname = safe_name(title) .. "." .. best.ext
    local id, dl_status, output = ludo.newDownload(
        best.url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "http://www.amadeus.tv/" })
    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("AmadeusTV: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("AmadeusTV: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("AmadeusTV: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
