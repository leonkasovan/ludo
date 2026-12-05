-- aparat.lua
--
-- Ludo plugin for aparat.com (Iranian video host).
-- Ported from yt-dlp aparat.py (AparatIE).
--
-- The page (or its embed fallback) carries a JS settings object:
--     options = { multiSRC: [[{ src, type, label }, ...]], poster, duration };
-- `multiSRC` is a list of source groups; each item is a direct file or an
-- HLS playlist identified by its MIME type.

local plugin = { name = "Aparat", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local EMBED_BASE = "http://www.aparat.com/video/video/embed/vt/frame/showvideo/yes/videohash/"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'"))
end

-- Minimal lenient decoder for the JS object literal used by aparat:
-- bare keys, single- or double-quoted strings, numbers, true/false/null,
-- nested objects and arrays. Returns nil on failure.
local function lenient_decode(text)
    local i = 1
    local function ws()
        while i <= #text and text:sub(i, i):match("%s") do i = i + 1 end
    end
    local parse_value
    local function parse_string()
        local q = text:sub(i, i)
        i = i + 1
        local buf = {}
        while i <= #text do
            local c = text:sub(i, i)
            if c == q then i = i + 1; return table.concat(buf) end
            if c == "\\" then
                local n = text:sub(i + 1, i + 1)
                buf[#buf + 1] = (n == "n" and "\n") or (n == "t" and "\t") or n
                i = i + 2
            else
                buf[#buf + 1] = c
                i = i + 1
            end
        end
        return nil
    end
    function parse_value()
        ws()
        local c = text:sub(i, i)
        if c == "{" then
            i = i + 1
            local obj = {}
            while true do
                ws()
                if text:sub(i, i) == "}" then i = i + 1; return obj end
                local key
                if text:sub(i, i):match("[\"']") then key = parse_string()
                else
                    local k = text:match("^[%w_$]+", i)
                    if not k then return nil end
                    key = k; i = i + #k
                end
                ws()
                if text:sub(i, i) ~= ":" then return nil end
                i = i + 1
                obj[key] = parse_value()
                ws()
                local d = text:sub(i, i)
                if d == "," then i = i + 1
                elseif d == "}" then i = i + 1; return obj
                else return nil end
            end
        elseif c == "[" then
            i = i + 1
            local arr = {}
            while true do
                ws()
                if text:sub(i, i) == "]" then i = i + 1; return arr end
                arr[#arr + 1] = parse_value()
                ws()
                local d = text:sub(i, i)
                if d == "," then i = i + 1
                elseif d == "]" then i = i + 1; return arr
                else return nil end
            end
        elseif c == '"' or c == "'" then
            return parse_string()
        elseif text:sub(i, i + 3) == "true" then i = i + 4; return true
        elseif text:sub(i, i + 4) == "false" then i = i + 5; return false
        elseif text:sub(i, i + 3) == "null" then i = i + 4; return nil
        else
            local n = text:match("^-?%d+%.?%d*[eE]?[-+]?%d*", i)
            if not n then return nil end
            i = i + #n
            return tonumber(n)
        end
    end
    local ok, val = pcall(parse_value)
    return ok and val or nil
end

-- Pull the `options = {...};` object out of the page.
-- The assignment must not be preceded by another identifier character, so
-- `multiSRC: [[{...` inside the object cannot be mistaken for the start.
local function parse_options(html)
    local _, e = html:find("[^%w_%.]options%s*=%s*{")
    local _, ae = html:find("^options%s*=%s*{")
    local pe = e or ae
    if not pe then return nil end
    -- The pattern ends on the opening brace; brace-match from there.
    local start = pe
    local depth, quote, escaped = 0, nil, false
    for i = start, #html do
        local c = html:sub(i, i)
        if escaped then
            escaped = false
        elseif c == "\\" and quote then
            escaped = true
        elseif quote then
            if c == quote then quote = nil end
        elseif c == '"' or c == "'" then
            quote = c
        elseif c == "{" then
            depth = depth + 1
        elseif c == "}" then
            depth = depth - 1
            if depth == 0 then
                return lenient_decode(html:sub(start, i))
            end
        end
    end
    return nil
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "aparat.com" and host ~= "www.aparat.com" then return false end
    return url:match("^https?://[^/]+/v/[%w]+") ~= nil
        or url:match("/videohash/[%w]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/v/([%w]+)") or url:match("/videohash/([%w]+)")
    if not video_id then
        ludo.logError("Aparat: could not extract video id from " .. url)
        return
    end

    ludo.logInfo("Aparat: fetching " .. video_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    local opts = (status == 200) and parse_options(body) or nil

    -- Fall back to the dedicated embed page when the page has no options.
    if not opts then
        ludo.logInfo("Aparat: no options on the page, trying the embed endpoint")
        local embed_body, embed_status = http.get(EMBED_BASE .. video_id, {
            user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        })
        if embed_status ~= 200 then
            ludo.logError("Aparat: embed HTTP " .. tostring(embed_status))
            return
        end
        body, opts = embed_body, parse_options(embed_body)
    end

    if not opts then
        ludo.logError("Aparat: could not find the options object")
        return
    end

    -- Title: og:title/meta, else the videoTitle element.
    local title = html_unescape(
        body:match('<meta[^>]-property="og:title"[^>]-content="([^"]*)"'))
        or html_unescape(body:match('id="videoTitle"[^>]*>%s*([^<]+)'))
        or ("Aparat " .. video_id)
    ludo.logInfo("Aparat: \"" .. tostring(title) .. "\""
        .. (opts.duration and (" (" .. tostring(opts.duration) .. "s)") or ""))

    -- Collect direct MP4 sources and HLS playlists from multiSRC.
    local mp4_formats, m3u8_urls = {}, {}
    for _, group in ipairs(opts.multiSRC or {}) do
        for _, item in ipairs(group) do
            if type(item) == "table" and type(item.src) == "string"
                and item.src:match("^https?://") then
                if item.type == "application/vnd.apple.mpegurl" then
                    m3u8_urls[#m3u8_urls + 1] = item.src
                else
                    local height = tonumber((item.label or ""):match("(%d+)[pP]"))
                    mp4_formats[#mp4_formats + 1] = { url = item.src, height = height or 0 }
                end
            end
        end
    end

    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"

    if #mp4_formats > 0 then
        table.sort(mp4_formats, function(a, b) return a.height > b.height end)
        local best = mp4_formats[1]
        ludo.logInfo("Aparat: selected "
            .. (best.height > 0 and (best.height .. "p") or "http source"))
        local id, dl_status, output = ludo.newDownload(
            best.url, outdir, ludo.DOWNLOAD_NOW, fname, { Referer = "https://www.aparat.com/" })
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("Aparat: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("Aparat: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("Aparat: preflight HTTP " .. tostring(dl_status))
        end
        return id
    end

    if #m3u8_urls > 0 then
        ludo.logInfo("Aparat: using HLS playlist")
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok, result = m3u8.download(m3u8_urls[1], outdir, fname,
            { Referer = "https://www.aparat.com/" })
        if ok then
            ludo.logSuccess("Aparat: saved → " .. tostring(result or fname))
        else
            ludo.logError("Aparat: HLS download failed: " .. tostring(result))
        end
        return
    end

    ludo.logError("Aparat: no playable sources in the options object")
end

return plugin
