-- aitube.lua
--
-- Ludo plugin for aitube.kz (Kazakhstan).
-- Ported from yt-dlp aitube.py (AitubeKZVideoIE).
--
-- The extractor needs no page scraping for media: every video is served from a
-- predictable HLS endpoint keyed only by the video id:
--     https://api-http.aitube.kz/kz.aitudala.aitube.staticaccess/video/<id>/video
-- Metadata (title/description) comes from the page's Next.js payload, with
-- <meta> tags as a fallback.

local plugin = { name = "Aitube KZ", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local HLS_BASE = "https://api-http.aitube.kz/kz.aitudala.aitube.staticaccess/video/"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'"))
end

-- Extract the <script id="__NEXT_DATA__"> payload.
local function next_data(html)
    local _, pe = html:find('id="__NEXT_DATA__"')
    if not pe then return nil end
    local start = html:find("{", pe)
    if not start then return nil end
    local depth, in_str, escaped = 0, false, false
    for i = start, #html do
        local c = html:sub(i, i)
        if escaped then escaped = false
        elseif c == "\\" and in_str then escaped = true
        elseif c == '"' then in_str = not in_str
        elseif not in_str then
            if c == "{" then depth = depth + 1
            elseif c == "}" then
                depth = depth - 1
                if depth == 0 then
                    local ok, val = pcall(json.decode, html:sub(start, i))
                    return ok and val or nil
                end
            end
        end
    end
    return nil
end

local function meta_content(html, name)
    local v = html:match('<meta[^>]-name="' .. name .. '"[^>]-content="([^"]*)"')
        or html:match('<meta[^>]-content="([^"]*)"[^>]-name="' .. name .. '"')
        or html:match('<meta[^>]-property="' .. name .. '"[^>]-content="([^"]*)"')
    return html_unescape(v)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "aitube.kz" then return false end
    -- /video?id=<id> or /embed/?id=<id>
    if not (url:match("^https?://aitube%.kz/video%?") or url:match("^https?://aitube%.kz/embed/%?")) then
        return false
    end
    return url:match("[?&]id=([%w%-]+)") ~= nil
end

function plugin.process(url)
    local video_id = url:match("[?&]id=([%w%-]+)")
    if not video_id then
        ludo.logError("Aitube: could not extract video id from " .. url)
        return
    end

    ludo.logInfo("Aitube: fetching " .. video_id)

    local title, description
    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status == 200 then
        local nd = next_data(body)
        local info = nd and nd.props and nd.props.pageProps and nd.props.pageProps.videoInfo
        if type(info) == "table" then
            title = info.title
            description = info.description
        end
        title = title or meta_content(body, "og:title") or meta_content(body, "name")
        description = description or meta_content(body, "description")
    else
        ludo.logInfo("Aitube: page HTTP " .. tostring(status) .. ", continuing with metadata-free download")
    end

    title = title or ("Aitube " .. video_id)
    ludo.logInfo("Aitube: \"" .. tostring(title) .. "\""
        .. (description and (" — " .. tostring(description):sub(1, 100)) or ""))

    -- Media is a fixed HLS endpoint; no extraction needed.
    local hls_url = HLS_BASE .. video_id .. "/video"
    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok, result = m3u8.download(hls_url, ludo.getOutputDirectory(), fname,
        { Referer = "https://aitube.kz/" })
    if ok then
        ludo.logSuccess("Aitube: saved → " .. tostring(result or fname))
    else
        ludo.logError("Aitube: HLS download failed: " .. tostring(result))
    end
end

return plugin
