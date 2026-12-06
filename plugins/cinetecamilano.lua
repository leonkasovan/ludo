-- cinetecamilano.lua
-- Ludo plugin for Cineteca Milano films.
-- Ported from yt-dlp cinetecamilano.py (CinetecaMilanoIE).
--
--   https://www.cinetecamilano.it/api/catalogo/<id>/?  →  { success, archive }
--   archive.drm.hls is the playlist. The endpoint expects a `cnt-token` cookie
--   and answers 500 (or non-JSON) when it is missing, which means the film is
--   gated — reported as login-required rather than as a parse failure.

local plugin = { name = "Cineteca Milano", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local BASE = "https://www.cinetecamilano.it"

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
    if host ~= "cinetecamilano.it" and host ~= "www.cinetecamilano.it" then
        return false
    end
    return url:match("^https?://[^/]+/film/%d+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/film/(%d+)")
    if not video_id then
        ludo.logError("CinetecaMilano: could not extract the film id from " .. url)
        return
    end

    ludo.logInfo("CinetecaMilano: fetching " .. video_id)

    -- An optional cnt-token cookie authorises member-only films.
    local cookie_path = ludo.getOutputDirectory() .. "/cinetecamilano_cookies.txt"
    local ck = io.open(cookie_path, "r")
    local headers = {
        Accept = "application/json",
        Referer = url,
    }
    if ck then
        ck:close()
        http.set_cookie(cookie_path)
        local token = http.read_cookie(cookie_path, "cnt-token")
        if token and token ~= "" then
            headers["Authorization"] = "Bearer " .. token
        end
    end

    local api = BASE .. "/api/catalogo/" .. video_id .. "/?"
    local body, status = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = headers,
    })
    if status == 500 then
        ludo.logError("CinetecaMilano: this film requires a login "
            .. "(export cookies to " .. cookie_path .. ")")
        return
    elseif status ~= 200 then
        ludo.logError("CinetecaMilano: API HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("CinetecaMilano: could not parse the API response "
            .. "(a login cookie may be required)")
        return
    end
    if not data.success or type(data.archive) ~= "table" then
        ludo.logError("CinetecaMilano: no film information for " .. video_id)
        return
    end

    local archive = data.archive
    local title = archive.title or ("film " .. video_id)
    ludo.logInfo("CinetecaMilano: \"" .. tostring(title) .. "\""
        .. (type(archive.duration) == "number" and
            (" (" .. math.floor(archive.duration / 60) .. "min)") or ""))

    local hls = archive.drm and archive.drm.hls
    if type(hls) ~= "string" or hls == "" then
        ludo.logError("CinetecaMilano: no HLS playlist for film " .. video_id)
        return
    end
    if not hls:match("^https?://") then
        hls = BASE .. (hls:sub(1, 1) == "/" and "" or "/") .. hls
    end

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok_dl, result = m3u8.download(hls, ludo.getOutputDirectory(), fname,
        { Referer = url })
    if ok_dl then
        ludo.logSuccess("CinetecaMilano: saved → " .. tostring(result or fname))
    else
        ludo.logError("CinetecaMilano: HLS download failed: " .. tostring(result))
    end
end

return plugin
