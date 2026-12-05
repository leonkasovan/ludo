-- academicearth.lua
--
-- Ludo plugin for academicearth.org course playlists.
-- Ported from yt-dlp academicearth.py (AcademicEarthCourseIE).
--
-- The page lists each lecture as an external link (<li class="lecture-preview">
-- <a href="...">), typically to YouTube. yt-dlp yields those URLs directly;
-- this plugin re-queues them so the matching plugin handles each lecture.

local plugin = { name = "Academic Earth", version = "20261205", creator = "Ludo" }

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'")
        :gsub("%s+", " "))
        :gsub("^%s+", ""):gsub("%s+$", "")
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "academicearth.org" and host ~= "www.academicearth.org" then return false end
    return url:match("^https?://[^/]+/playlists/[^/?#]+") ~= nil
end

function plugin.process(url)
    local playlist_id = url:match("/playlists/([^/?#]+)")
    if not playlist_id then
        ludo.logError("AcademicEarth: could not extract playlist id from " .. url)
        return
    end

    ludo.logInfo("AcademicEarth: fetching playlist " .. playlist_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("AcademicEarth: page HTTP " .. tostring(status))
        return
    end

    local title = html_unescape(body:match('<h1 class="playlist%-name"[^>]*%s*>%s*(.-)%s*</h1>'))
        or playlist_id
    local description = html_unescape(body:match('<p class="excerpt"[^>]*%s*>%s*(.-)%s*</p>'))

    ludo.logInfo("AcademicEarth: \"" .. tostring(title) .. "\"")

    local urls, seen = {}, {}
    for href in body:gmatch('<li class="lecture%-preview">%s*<a target="_blank" href="([^"]+)">') do
        local u = html_unescape(href)
        if u and not seen[u] then
            seen[u] = true
            urls[#urls + 1] = u
        end
    end

    if #urls == 0 then
        ludo.logError("AcademicEarth: no lecture links found on the playlist page")
        return
    end

    ludo.logInfo("AcademicEarth: " .. #urls .. " lectures, queueing...")
    local queued = 0
    for _, u in ipairs(urls) do
        if ludo.addURL and ludo.addURL(u) then queued = queued + 1 end
    end
    if queued > 0 then
        ludo.logSuccess("AcademicEarth: queued " .. queued .. "/" .. #urls
            .. " lectures from \"" .. tostring(title) .. "\"")
    else
        ludo.logError("AcademicEarth: could not queue lectures")
    end
end

return plugin
