-- btvplus.lua
--
-- Ludo plugin for btvplus.bg.
-- Ported from yt-dlp btvplus.py (BTVPlusIE).
--
-- Two hops:
--   1. the page declares `var videoUrl = '<path>';`
--   2. that path returns JSON whose `config` string embeds a videojs(...) call
--      with a `sources` array (HLS).
--
-- The `config` value is JS, so the videojs payload is extracted with a
-- brace/quote-aware scan rather than strict JSON.

local plugin = { name = "bTV Plus", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&#x27;", "'")
        :gsub("&nbsp;", " "))
end

local function og_value(html, prop)
    local v = html:match('<meta[^>]-property="' .. prop .. '"[^>]-content="([^"]*)"')
        or html:match('<meta[^>]-content="([^"]*)"[^>]-property="' .. prop .. '"')
    return html_unescape(v)
end

-- Collect {url=, type=} from the `sources: [ { src: "...", type: "..." } ]`
-- array inside the videojs config text. The text arrives JSON-escaped, so
-- quotes may appear as \" and the key may be bare or quoted.
local function videojs_sources(text)
    -- Tolerate backslash-escaped quotes throughout.
    text = text:gsub('\\"', '"')

    local _, arr_start = text:find('["\']?sources["\']?%s*:%s*%[')
    if not arr_start then return {} end

    local depth, quote, escaped = 1, nil, false
    local out = {}
    local arr_end
    for i = arr_start + 1, #text do
        local c = text:sub(i, i)
        if escaped then escaped = false
        elseif c == "\\" and quote then escaped = true
        elseif quote then
            if c == quote then quote = nil end
        elseif c == '"' or c == "'" then
            quote = c
        elseif c == "[" then
            depth = depth + 1
        elseif c == "]" then
            depth = depth - 1
            if depth == 0 then arr_end = i break end
        end
    end
    if not arr_end then return {} end

    -- Parse each { ... } object inside the array. Keys may be bare or quoted,
    -- so allow an optional closing quote before the ':'
    -- (e.g. `"src": "..."` and `src: '...'`).
    local body = text:sub(arr_start + 1, arr_end - 1)
    for obj in body:gmatch("{([^}]*)}") do
        local src = obj:match('src["\']?%s*:%s*"([^"]+)"')
            or obj:match("src[\"']?%s*:%s*'([^']+)'")
        local typ = obj:match('type["\']?%s*:%s*"([^"]+)"')
            or obj:match("type[\"']?%s*:%s*'([^']+)'")
        if src and src ~= "" then
            out[#out + 1] = { url = src, type = typ }
        end
    end
    return out
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "btvplus.bg" and host ~= "www.btvplus.bg" then return false end
    return url:match("^https?://[^/]+/produkt/[%w%-]+/%d+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/produkt/[%w%-]+/(%d+)")
    if not video_id then
        ludo.logError("bTV+: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("bTV+: fetching " .. video_id)

    local page, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("bTV+: page HTTP " .. tostring(status))
        return
    end

    local title = og_value(page, "og:title")
        or html_unescape(page:match('<h1[^>]*>([^<]+)</h1>'))
        or ("bTV+ " .. video_id)
    title = title:gsub("^%s+", ""):gsub("%s+$", "")
    ludo.logInfo("bTV+: \"" .. title .. "\"")

    local player_path = page:match("var%s+videoUrl%s*=%s*[\"']([^\"']+)[\"']")
        or page:match("videoUrl%s*:%s*[\"']([^\"']+)[\"']")
    if not player_path then
        ludo.logError("bTV+: could not find videoUrl on the page")
        return
    end

    local player_url = player_path
    if not player_url:match("^https?://") then
        player_url = "https://btvplus.bg" .. (player_url:sub(1, 1) == "/" and "" or "/") .. player_url
    end

    local body, pstatus = http.get(player_url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Referer = url, Accept = "application/json" },
    })
    if pstatus ~= 200 then
        ludo.logError("bTV+: player config HTTP " .. tostring(pstatus))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("bTV+: could not parse the player config")
        return
    end

    -- `config` is itself a JS/JSON string holding the videojs call.
    local config = data.config
    if type(config) ~= "table" then config = tostring(config or "") end
    local text = type(config) == "string" and config or ""

    local sources = videojs_sources(text)
    local hls_url
    for _, s in ipairs(sources) do
        if (s.type and s.type:find("mpegurl", 1, true)) or s.url:match("%.m3u8") then
            hls_url = s.url
            break
        end
    end

    if not hls_url then
        ludo.logError("bTV+: no HLS source in the videojs config")
        return
    end

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok_dl, result = m3u8.download(hls_url, ludo.getOutputDirectory(), fname,
        { Referer = "https://btvplus.bg/" })
    if ok_dl then
        ludo.logSuccess("bTV+: saved → " .. tostring(result or fname))
    else
        ludo.logError("bTV+: HLS download failed: " .. tostring(result))
    end
end

return plugin
