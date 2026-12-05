-- abcotvs.lua
--
-- Ludo plugin for ABC Owned Television Stations (abc7news.com, 6abc.com, …).
-- Ported from yt-dlp abcotvs.py (ABCOTVSIE, ABCOTVSClipsIE).
--
-- Two independent APIs, both returning JSON:
--   abc<site>.com/<story>/<id>  →  https://api.abcotvs.com/v2/content?id=<id>&key=otv.web.<station>.story&station=<station>
--   clips.abcotvs.com/.../video/<id>  →  https://clips.abcotvs.com/vogo/video/getByIds?ids=<id>
-- The story response may nest the video under featuredMedia.video.

local plugin = { name = "ABC OTVS", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

-- Call letters for each station subdomain (yt-dlp _SITE_MAP).
local SITE_MAP = {
    ["6abc"] = "wpvi",
    ["abc11"] = "wtvd",
    ["abc13"] = "ktrk",
    ["abc30"] = "kfsn",
    ["abc7"] = "kabc",
    ["abc7chicago"] = "wls",
    ["abc7news"] = "kgo",
    ["abc7ny"] = "wabc",
}

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function get_json(api_url)
    local body, status = http.get(api_url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then return nil, "HTTP " .. tostring(status) end
    local ok, data = pcall(json.decode, body)
    if not ok then return nil, "JSON decode failed" end
    return data, nil
end

-- Queue the best source from a video record (m3u8 or mp4).
local function queue_video(video, title, referer)
    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"

    local m3u8_url = video.m3u8
    if type(m3u8_url) == "string" and m3u8_url ~= "" then
        m3u8_url = m3u8_url:gsub("%?.*$", "")
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok, result = m3u8.download(m3u8_url, outdir, fname, { Referer = referer })
        if ok then
            ludo.logSuccess("ABC OTVS: saved → " .. tostring(result or fname))
        else
            ludo.logError("ABC OTVS: HLS download failed: " .. tostring(result))
        end
        return
    end

    local mp4_url = video.mp4
    if type(mp4_url) == "string" and mp4_url ~= "" then
        local id, dl_status, output = ludo.newDownload(
            mp4_url, outdir, ludo.DOWNLOAD_NOW, fname, { Referer = referer })
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("ABC OTVS: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("ABC OTVS: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("ABC OTVS: preflight HTTP " .. tostring(dl_status))
        end
        return id
    end

    ludo.logError("ABC OTVS: no playable source (m3u8/mp4) in the API response")
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = url:match("^https?://([^/]+)/")
    if not host then return false end
    host = host:lower()
    if host == "clips.abcotvs.com" then
        return url:match("^https?://clips%.abcotvs%.com/video/%d+") ~= nil
            or url:match("^https?://clips%.abcotvs%.com/[%w%-]+/video/%d+") ~= nil
    end
    -- abc7news.com, abc7ny.com, 6abc.com, … on stories ending in /<digits>
    local site = host:match("^(abc%d+%a*)%.com$") or host:match("^(6abc)%.com$")
    if site and SITE_MAP[site] then
        return url:match("/%d+/?$") ~= nil or url:match("/%d+[?#]") ~= nil
    end
    return false
end

function plugin.process(url)
    local host = (url:match("^https?://([^/]+)/") or ""):lower()

    -- ── clips.abcotvs.com ────────────────────────────────────────────────
    if host == "clips.abcotvs.com" then
        local video_id = url:match("/video/(%d+)")
        if not video_id then
            ludo.logError("ABC OTVS: could not extract clip id from " .. url)
            return
        end
        ludo.logInfo("ABC OTVS: clip " .. video_id)
        local data, err = get_json(
            "https://clips.abcotvs.com/vogo/video/getByIds?ids=" .. video_id)
        if not data then
            ludo.logError("ABC OTVS: clips API failed: " .. tostring(err))
            return
        end
        local v = data.results and data.results[1]
        if type(v) ~= "table" then
            ludo.logError("ABC OTVS: no clip data in API response")
            return
        end
        local title = v.title or ("ABC clip " .. video_id)
        ludo.logInfo("ABC OTVS: \"" .. tostring(title) .. "\"")
        return queue_video({ m3u8 = v.videoURL }, title, url)
    end

    -- ── station story pages ──────────────────────────────────────────────
    local site = host:match("^(abc%d+%a*)%.com$") or host:match("^(6abc)%.com$")
    local station = site and SITE_MAP[site]
    local video_id = url:match("/(%d+)/?$") or url:match("/(%d+)[?#]")
    if not station or not video_id then
        ludo.logError("ABC OTVS: unsupported URL " .. url)
        return
    end

    local display_id = url:match("/([%w%-]+)/%d+/?$") or video_id
    ludo.logInfo("ABC OTVS: story " .. video_id .. " (" .. station .. ")")

    local api = "https://api.abcotvs.com/v2/content?id=" .. video_id
        .. "&key=otv.web." .. station .. ".story&station=" .. station
    local data, err = get_json(api)
    if not data or type(data.data) ~= "table" then
        ludo.logError("ABC OTVS: content API failed: " .. tostring(err))
        return
    end

    local d = data.data
    local video = (type(d.featuredMedia) == "table" and type(d.featuredMedia.video) == "table")
        and d.featuredMedia.video or d
    local title = video.title or video.linkText or ("ABC " .. display_id)
    ludo.logInfo("ABC OTVS: \"" .. tostring(title) .. "\"")
    return queue_video(video, title, url)
end

return plugin
