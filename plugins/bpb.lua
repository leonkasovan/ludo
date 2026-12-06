-- bpb.lua
--
-- Ludo plugin for Bundeszentrale für politische Bildung (bpb.de) media.
-- Ported from yt-dlp bpb.py (BpbIE).
--
-- The page renders a Vue component:
--     <bpb-player :sources="[{...}]" poster="...">
-- `:sources` is a JS expression (single quotes, bare keys) holding an array of
-- { src, type, label }, where type is the MIME type and label the resolution.

local plugin = { name = "bpb.de", version = "20261206", creator = "Ludo" }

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
        :gsub("&nbsp;", " "):gsub("&shy;", ""))
end

local function og_value(html, prop)
    local v = html:match('<meta[^>]-property="' .. prop .. '"[^>]-content="([^"]*)"')
        or html:match('<meta[^>]-content="([^"]*)"[^>]-property="' .. prop .. '"')
        or html:match('<meta[^>]-name="' .. prop .. '"[^>]-content="([^"]*)"')
    return html_unescape(v)
end

-- Decode an HTML-escaped JS/JSON array of objects into attribute tables.
-- Keys may be bare (`src:`) or quoted (`"src":`), so an optional closing quote
-- is allowed before the ':'; both single- and double-quoted values are read.
local function parse_sources(expr)
    local out = {}
    for obj in expr:gmatch("{([^}]*)}") do
        local function field(k)
            local v = obj:match(k .. '["\']?%s*:%s*"([^"]*)"')
                or obj:match(k .. "[\"']?%s*:%s*'([^']*)'")
            return v and html_unescape(v) or nil
        end
        local src = field("src")
        if src and src ~= "" then
            out[#out + 1] = { url = src, type = field("type"), label = field("label") }
        end
    end
    return out
end

-- Media pages carry their id as a standalone numeric path segment, e.g.
--   /mediathek/297/joachim-gauck...
--   /mediathek/video/522184/krieg-flucht.../
--   /517806/die-weltanschauung-der-neuen-rechten/
-- A bare digit inside a slug (e.g. /termine-2026/) is not a media id, so the
-- id must be a whole segment. This mirrors BpbIE's `(?:[^/?#]+/)*(?P<id>\d+)`
-- regexp, which back-tracks to the first segment that is entirely numeric.
local function extract_id(url)
    local path = url:match("^https?://[^/]+/([^?#]*)")
    if not path then return nil end
    for segment in path:gmatch("[^/]+") do
        if segment:match("^%d+$") then return segment end
    end
    return nil
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "bpb.de" and host ~= "www.bpb.de" and host ~= "m.bpb.de" then
        return false
    end
    return extract_id(url) ~= nil
end

function plugin.process(url)
    local video_id = extract_id(url)
    if not video_id then
        ludo.logError("bpb: could not extract the media id from " .. url)
        return
    end

    ludo.logInfo("bpb: fetching " .. video_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("bpb: page HTTP " .. tostring(status))
        return
    end

    local title = og_value(body, "og:title")
        or html_unescape(body:match('class="opening%-header__title"[^>]*>%s*([^<]+)'))
        or ("bpb " .. video_id)
    title = title:gsub("%s+", " "):gsub("^%s+", ""):gsub("%s+$", "")
    ludo.logInfo("bpb: \"" .. title .. "\"")

    -- <bpb-player :sources="[...]" poster="...">
    local tag = body:match("<bpb%-player[^>]*>")
    if not tag then
        ludo.logError("bpb: no <bpb-player> element on the page")
        return
    end

    -- The attribute value inside the tag is HTML-escaped, so unescape it
    -- before looking for the JS object literal.
    local expr = tag:match(':sources%s*=%s*"([^"]*)"')
        or tag:match(":sources%s*=%s*'([^']*)'")
    if not expr then
        ludo.logError("bpb: <bpb-player> has no :sources binding")
        return
    end
    expr = html_unescape(expr)

    local sources = parse_sources(expr)
    if #sources == 0 then
        ludo.logError("bpb: :sources contained no usable entries")
        return
    end

    -- Prefer audio-only (the podcast case) or the highest-resolution video.
    local best, best_score = nil, -1
    for _, s in ipairs(sources) do
        local score = 0
        local height = tonumber((s.label or ""):match("(%d+)%s*[pP]"))
            or tonumber((s.label or ""):match("x(%d+)"))
        if height then score = height end
        -- A `high`/`_v.mp4` suffix is preferred within the same resolution.
        if s.url:match("[_-]high%.") or s.url:match("_v%.") then score = score + 10000 end
        if score > best_score then best, best_score = s, score end
    end

    local ext = "mp4"
    if best.type then ext = best.type:match("/([%w]+)") or "mp4" end
    if best.url:match("%.m3u8") then ext = "mp4" end

    ludo.logInfo("bpb: selected " .. tostring(best.label or ext)
        .. " (" .. tostring(best.type or "unknown type") .. ")")

    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. "." .. ext
    local hdrs = { Referer = "https://www.bpb.de/" }

    if best.url:match("%.m3u8") or (best.type or ""):find("mpegurl", 1, true) then
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok_dl, result = m3u8.download(best.url, outdir, fname, hdrs)
        if ok_dl then
            ludo.logSuccess("bpb: saved → " .. tostring(result or fname))
        else
            ludo.logError("bpb: HLS download failed: " .. tostring(result))
        end
        return
    end

    local id, dl_status, output = ludo.newDownload(
        best.url, outdir, ludo.DOWNLOAD_NOW, fname, hdrs)
    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("bpb: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("bpb: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("bpb: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
