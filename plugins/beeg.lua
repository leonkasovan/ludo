-- beeg.lua
--
-- Ludo plugin for beeg.com.
-- Ported from yt-dlp beeg.py (BeegIE).
--
-- A public facts endpoint describes the file and its HLS renditions:
--     https://store.externulls.com/facts/file/<id>
--     → { file: { hls_resources: { fl_cdn_720: "<path>" }, stuff: {...} }, tags[] }
-- Each resource path is served from https://video.beeg.com/<path>.

local plugin = { name = "Beeg", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local FACTS = "https://store.externulls.com/facts/file/"
local VIDEO_BASE = "https://video.beeg.com/"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Extract the numeric video id from either accepted URL form:
--   https://beeg.com/-<id>          (legacy)
--   https://beeg.com/video/-<id>    (current)
-- '-' is a Lua quantifier, so the optional leading dash must be escaped.
local function extract_id(url)
    return url:match("^https?://[^/]+/video/%-?(%d+)")
        or url:match("^https?://[^/]+/%-?(%d+)")
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "beeg.com" and host ~= "www.beeg.com" then return false end
    return extract_id(url) ~= nil
end

function plugin.process(url)
    local video_id = extract_id(url)
    if not video_id then
        ludo.logError("Beeg: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("Beeg: fetching " .. video_id)

    local body, status = http.get(FACTS .. video_id, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json", Referer = "https://beeg.com/" },
    })
    if status ~= 200 then
        ludo.logError("Beeg: facts API HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("Beeg: could not parse the facts response")
        return
    end

    local file = data.file
    if type(file) ~= "table" then
        ludo.logError("Beeg: no file data for " .. video_id)
        return
    end

    -- hls_resources lives on the file, or on the lowest-id fact.
    local resources = type(file.hls_resources) == "table" and file.hls_resources or nil
    if not resources then
        local first_fact
        for _, fact in ipairs(data.fc_facts or {}) do
            if type(fact) == "table" and fact.hls_resources then
                if not first_fact or (tonumber(fact.id) or 0) < (tonumber(first_fact.id) or 0) then
                    first_fact = fact
                end
            end
        end
        resources = first_fact and first_fact.hls_resources
    end
    if type(resources) ~= "table" then
        ludo.logError("Beeg: no HLS resources for " .. video_id)
        return
    end

    -- Pick the highest fl_cdn_<height>; each is an HLS playlist path.
    local chosen, chosen_height = nil, -1
    for key, path in pairs(resources) do
        if type(path) == "string" and path ~= "" then
            local height = tonumber(key:match("fl_cdn_(%d+)")) or 0
            if height > chosen_height then chosen, chosen_height = path, height end
        end
    end
    if not chosen then
        ludo.logError("Beeg: no non-empty HLS resource for " .. video_id)
        return
    end

    local stuff = type(file.stuff) == "table" and file.stuff or {}
    local title = stuff.sf_name or ("beeg_" .. video_id)
    ludo.logInfo("Beeg: \"" .. tostring(title) .. "\""
        .. (chosen_height >= 0 and (" (" .. chosen_height .. "p)") or ""))

    local hls_url = VIDEO_BASE .. chosen:gsub("^/", "")
    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok_dl, result = m3u8.download(hls_url, ludo.getOutputDirectory(), fname,
        { Referer = "https://beeg.com/" })
    if ok_dl then
        ludo.logSuccess("Beeg: saved → " .. tostring(result or fname))
    else
        ludo.logError("Beeg: HLS download failed: " .. tostring(result))
    end
end

return plugin
