-- agalega.lua
--
-- Ludo plugin for agalega.gal (CRTVG, Galicia).
-- Ported from yt-dlp agalega.py (AGalegaIE).
--
-- The site issues a short-lived JWT from a public endpoint, which authorises
-- the content API:
--   POST https://www.agalega.gal/api/fetch-api/jwt/token  {"client":"crtvg",...}
--     → { access: "<jwt>" }
--   GET  https://api-agalega.interactvty.com/api/2.0/contents/content_resources/<id>/
--     with  Authorization: jwtok <jwt>  →  { results: [ { media_url } ] }
--
-- The token is refreshed per run because its lifetime is not guaranteed
-- beyond the current request; no expiry decoding is done here.

local plugin = { name = "Agalega", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function fetch_token()
    local body, status = http.post(
        "https://www.agalega.gal/api/fetch-api/jwt/token",
        json.encode({ username = json.null, password = json.null,
                      client = "crtvg", checkExistsCookies = false }),
        {
            user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
            headers = { ["Content-Type"] = "application/json", Accept = "application/json" },
        })
    if status ~= 200 then return nil, "token HTTP " .. tostring(status) end
    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" or type(data.access) ~= "string" then
        return nil, "no access token in response"
    end
    return data.access, nil
end

local function call_api(token, endpoint, query)
    local url = "https://api-agalega.interactvty.com/api/2.0/contents/" .. endpoint
    if query then url = url .. "?" .. query end
    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = {
            ["Authorization"] = "jwtok " .. token,
            Accept = "application/json",
        },
    })
    if status ~= 200 then return nil, "HTTP " .. tostring(status) end
    local ok, data = pcall(json.decode, body)
    if not ok then return nil, "JSON decode failed" end
    return data, nil
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "agalega.gal" and host ~= "www.agalega.gal" then return false end
    return url:match("^https?://[^/]+/videos/%d+") ~= nil
        or url:match("^https?://[^/]+/videos/detail/%d+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/videos/detail/(%d+)") or url:match("/videos/(%d+)")
    if not video_id then
        ludo.logError("Agalega: could not extract video id from " .. url)
        return
    end

    ludo.logInfo("Agalega: fetching " .. video_id)

    local token, token_err = fetch_token()
    if not token then
        ludo.logError("Agalega: could not obtain an access token: " .. tostring(token_err))
        return
    end

    -- Content metadata (optional; failure is not fatal).
    local content = select(1, call_api(token, "content/" .. video_id .. "/",
        "optional_fields=image,is_premium,short_description,has_subtitle"))

    local resources, res_err = call_api(token, "content_resources/" .. video_id .. "/",
        "optional_fields=media_url")
    if not resources then
        ludo.logError("Agalega: resource API failed: " .. tostring(res_err))
        return
    end

    local title = (type(content) == "table" and content.name) or ("Agalega " .. video_id)
    local description = type(content) == "table"
        and (content.description or content.short_description) or nil
    ludo.logInfo("Agalega: \"" .. tostring(title) .. "\""
        .. (description and (" — " .. tostring(description):sub(1, 100)) or ""))

    local m3u8_url
    for _, r in ipairs(resources.results or {}) do
        if type(r) == "table" and type(r.media_url) == "string"
            and r.media_url:match("^https?://") then
            m3u8_url = r.media_url
            break
        end
    end
    if not m3u8_url then
        ludo.logError("Agalega: no media_url in the resource API response")
        return
    end

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok, result = m3u8.download(m3u8_url, ludo.getOutputDirectory(), fname,
        { Referer = "https://www.agalega.gal/" })
    if ok then
        ludo.logSuccess("Agalega: saved → " .. tostring(result or fname))
    else
        ludo.logError("Agalega: HLS download failed: " .. tostring(result))
    end
end

return plugin
