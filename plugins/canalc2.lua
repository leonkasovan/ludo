-- canalc2.lua
-- Ludo plugin for canalc2.tv (Strasbourg university channel).
-- Ported from yt-dlp canalc2.py (Canalc2IE).
--
--     http://www.canalc2.tv/video/<id>
--     → page lists `file = "…"` entries (direct MP4 or rtmp). Ludo cannot play
--       RTMP, so only http(s) sources are used.

local plugin = { name = "CanalC2", version = "20261206", creator = "Ludo" }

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

local function extract_id(url)
    return url:match("canalc2%.tv/video/(%d+)")
        or url:match("[?&]idVideo=(%d+)")
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "www.canalc2.tv" and host ~= "canalc2.tv"
        and host ~= "archives-canalc2.u-strasbg.fr" then
        return false
    end
    return extract_id(url) ~= nil
end

function plugin.process(url)
    local video_id = extract_id(url)
    if not video_id then
        ludo.logError("CanalC2: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("CanalC2: fetching " .. video_id)

    -- The canonical page is always the canalc2.tv one.
    local page_url = "http://www.canalc2.tv/video/" .. video_id
    local body, status = http.get(page_url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("CanalC2: page HTTP " .. tostring(status))
        return
    end

    local title = html_unescape(body:match('class="[^"]*col_description[^"]*".-<h3>(.-)</h3>'))
        or ("canalc2 " .. video_id)
    title = title:gsub("<[^>]+>", ""):gsub("%s+", " "):gsub("^%s+", ""):gsub("%s+$", "")
    ludo.logInfo("CanalC2: \"" .. title .. "\"")

    -- Collect http(s) sources from `file = "…"` entries; skip rtmp.
    local sources, seen = {}, {}
    for src in body:gmatch('file%s*=%s*["\']([^"\']+)["\']') do
        if src:match("^https?://") and not seen[src] then
            seen[src] = true
            local height = tonumber(src:match("_(%d+)%.mp4")) or 0
            sources[#sources + 1] = { url = src, height = height }
        end
    end

    if #sources == 0 then
        -- Fall back to a plain <video>/<source> element.
        local direct = body:match('<source[^>]+src="([^"]+)"')
            or body:match('<video[^>]+src="([^"]+)"')
        if direct and direct:match("^https?://") then
            sources[1] = { url = direct, height = 0 }
        end
    end

    if #sources == 0 then
        ludo.logError("CanalC2: no http video source on the page "
            .. "(the stream may be RTMP-only, which Ludo cannot play)")
        return
    end

    table.sort(sources, function(a, b) return a.height > b.height end)
    local best = sources[1]
    ludo.logInfo("CanalC2: selected "
        .. (best.height > 0 and (best.height .. "p") or "http source"))

    local ext = best.url:match("%.(%w+)$") or "mp4"
    local fname = safe_name(title) .. "." .. ext
    local id, dl_status, output = ludo.newDownload(
        best.url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = page_url })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("CanalC2: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("CanalC2: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("CanalC2: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
