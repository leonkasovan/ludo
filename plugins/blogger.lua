-- blogger.lua
--
-- Ludo plugin for Blogger (blogspot) video embeds.
-- Ported from yt-dlp blogger.py (BloggerIE).
--
-- https://www.blogger.com/video.g?token=<token>
-- The page embeds a JS object:
--     var VIDEO_CONFIG = { streams: [...], thumbnail, iframe_id }
-- Each stream has a `play_url`; the container type and duration are in its
-- query string (`mime=video/mp4`, `dur=76.068`).

local plugin = { name = "Blogger", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Query values here are already percent-decoded by the page in practice, but
-- a literal `+` still means space and %XX may appear; normalise both.
local function decode_value(v)
    if not v then return nil end
    v = v:gsub("+", " ")
    v = v:gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end)
    return v
end

-- Read one query-string parameter from a URL.
local function query_param(url, name)
    local query = url:match("%?([^#]*)") or ""
    for pair in query:gmatch("[^&]+") do
        local k, v = pair:match("^([^=]+)=(.*)$")
        if k == name then return decode_value(v) end
    end
    return nil
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "blogger.com" and host ~= "www.blogger.com" then return false end
    return url:match("^https?://[^/]+/video%.g%?token=") ~= nil
end

function plugin.process(url)
    local token = url:match("[?&]token=([^&#]+)")
    if not token then
        ludo.logError("Blogger: could not extract the token from " .. url)
        return
    end

    ludo.logInfo("Blogger: fetching video config")

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Blogger: page HTTP " .. tostring(status))
        return
    end

    -- `var VIDEO_CONFIG = {...}` — brace-match from the first '{'.
    local _, pe = body:find("VIDEO_CONFIG%s*=%s*{")
    if not pe then
        ludo.logError("Blogger: could not find VIDEO_CONFIG on the page")
        return
    end
    local start = body:find("{", pe - 1)
    if not start then
        ludo.logError("Blogger: malformed VIDEO_CONFIG")
        return
    end

    local depth, in_str, escaped, chunk
    depth, in_str, escaped = 0, false, false
    for i = start, #body do
        local c = body:sub(i, i)
        if escaped then escaped = false
        elseif c == "\\" and in_str then escaped = true
        elseif c == '"' then in_str = not in_str
        elseif not in_str then
            if c == "{" then depth = depth + 1
            elseif c == "}" then
                depth = depth - 1
                if depth == 0 then chunk = body:sub(start, i) break end
            end
        end
    end
    if not chunk then
        ludo.logError("Blogger: unterminated VIDEO_CONFIG")
        return
    end

    local ok, data = pcall(json.decode, chunk)
    if not ok or type(data) ~= "table" then
        ludo.logError("Blogger: could not parse VIDEO_CONFIG")
        return
    end

    local title = data.iframe_id or token
    ludo.logInfo("Blogger: " .. tostring(title))

    local streams = type(data.streams) == "table" and data.streams or {}
    local formats = {}
    for _, stream in ipairs(streams) do
        local play_url = type(stream) == "table" and stream.play_url or nil
        if type(play_url) == "string" and play_url:match("^https?://") then
            local mime = query_param(play_url, "mime") or "video/mp4"
            formats[#formats + 1] = {
                url = play_url,
                ext = mime:match("/([%w]+)$") or "mp4",
                format_id = stream.format_id,
            }
        end
    end

    if #formats == 0 then
        ludo.logError("Blogger: no playable streams in VIDEO_CONFIG")
        return
    end

    -- Prefer MP4 over WebM where both exist.
    table.sort(formats, function(a, b)
        if a.ext == b.ext then return false end
        return a.ext == "mp4"
    end)
    local best = formats[1]
    ludo.logInfo("Blogger: selected " .. tostring(best.ext)
        .. (best.format_id and (" (format " .. tostring(best.format_id) .. ")") or ""))

    local fname = safe_name(title) .. "." .. best.ext
    local id, dl_status, output = ludo.newDownload(
        best.url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://www.blogger.com/" })
    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Blogger: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Blogger: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Blogger: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
