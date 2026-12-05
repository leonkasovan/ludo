-- alphaporno.lua
--
-- Ludo plugin for alphaporno.com.
-- Ported from yt-dlp alphaporno.py (AlphaPornoIE).
--
-- The page embeds the media path in a small JS settings object:
--     video_url: 'https://.../file.mp4'
-- with metadata in RDFa <meta> tags. A stable `video_id` field is present on
-- most pages; when it is missing the display id from the URL is used instead.

local plugin = { name = "AlphaPorno", version = "20261205", creator = "Ludo" }

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'"))
end

-- Read a <meta property=NAME content=VALUE> in either attribute order.
local function meta_content(html, prop)
    local v = html:match('<meta[^>]-property="' .. prop .. '"[^>]-content="([^"]*)"')
        or html:match('<meta[^>]-content="([^"]*)"[^>]-property="' .. prop .. '"')
        or html:match('<meta[^>]-name="' .. prop .. '"[^>]-content="([^"]*)"')
        or html:match('<meta[^>]-content="([^"]*)"[^>]-name="' .. prop .. '"')
    return html_unescape(v)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "alphaporno.com" and host ~= "www.alphaporno.com" then return false end
    return url:match("^https?://[^/]+/videos/[^/?#]+") ~= nil
end

function plugin.process(url)
    local display_id = url:match("/videos/([^/?#]+)")
    if not display_id then
        ludo.logError("AlphaPorno: could not extract display id from " .. url)
        return
    end

    ludo.logInfo("AlphaPorno: fetching " .. display_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("AlphaPorno: page HTTP " .. tostring(status))
        return
    end

    local video_url = body:match("video_url%s*:%s*'([^']+)'")
        or body:match('video_url%s*:%s*"([^"]+)"')
    if not video_url then
        ludo.logError("AlphaPorno: could not find video_url on the page")
        return
    end

    local video_id = body:match("video_id%s*:%s*'([^']+)'")
        or body:match('video_id%s*:%s*"([^"]+)"')
        or body:match("/videos/(%d+)/")
        or display_id

    local title = meta_content(body, "description")
        or body:match('class="title"[^>]-itemprop="name"[^>]*>([^<]+)<')
        or display_id
    title = html_unescape(title)

    local duration = meta_content(body, "duration")
    ludo.logInfo("AlphaPorno: \"" .. tostring(title) .. "\""
        .. (duration and (" (" .. tostring(duration) .. ")") or "")
        .. " [id " .. tostring(video_id) .. "]")

    local ext = meta_content(body, "encodingFormat") or "video/mp4"
    ext = ext:match("/([%w]+)$") or "mp4"

    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = url })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("AlphaPorno: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("AlphaPorno: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("AlphaPorno: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
