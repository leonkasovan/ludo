-- aeonco.lua
--
-- Ludo plugin for aeon.co videos.
-- Ported from yt-dlp aeonco.py (AeonCoIE).
--
-- Aeon does not host video itself: the page's JSON-LD VideoObject carries an
-- `embedUrl` pointing at Vimeo (most items) or YouTube (some). yt-dlp hands
-- that URL to the matching extractor; Ludo does the same by re-queuing it so
-- the existing vimeo/youtube plugins handle it.

local plugin = { name = "Aeon", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function html_unescape(s)
    if not s then return nil end
    return (s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
        :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'")
        :gsub("&#x2F;", "/"):gsub("\\/", "/"))
end

-- Walk every ld+json block and return the first VideoObject's embedUrl.
local function find_embed_url(html)
    for block in html:gmatch('<script[^>]-type="application/ld%+json"[^>]*>(.-)</script>') do
        local decoded = html_unescape(block)
        local embed = decoded:match('"embedUrl"%s*:%s*"([^"]+)"')
        if embed then return embed end
        local ok, data = pcall(json.decode, decoded)
        if ok and type(data) == "table" then
            local candidates = data["@graph"] or { data }
            for _, node in ipairs(candidates) do
                if type(node) == "table" and node["@type"] == "VideoObject"
                    and type(node.embedUrl) == "string" then
                    return node.embedUrl
                end
            end
        end
    end
    return nil
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "aeon.co" and host ~= "www.aeon.co" then return false end
    return url:match("^https?://[^/]+/videos/[^/?#]+") ~= nil
end

function plugin.process(url)
    local slug = url:match("/videos/([^/?#]+)")
    if not slug then
        ludo.logError("Aeon: could not extract slug from " .. url)
        return
    end

    ludo.logInfo("Aeon: fetching " .. slug)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Aeon: page HTTP " .. tostring(status))
        return
    end

    local embed_url = find_embed_url(body)
    if not embed_url then
        ludo.logError("Aeon: no embed URL in the page's JSON-LD")
        return
    end
    if not embed_url:match("^https?://") then
        embed_url = "https:" .. embed_url:gsub("^//", "//")
    end

    ludo.logInfo("Aeon: embed → " .. embed_url)

    -- Aeon only embeds Vimeo or YouTube, and Ludo can resolve neither: the
    -- youtube plugin accepts music.youtube.com only, and there is no vimeo
    -- plugin. Queueing would report success for a URL that silently falls
    -- through to a direct download of the player page.
    local host = (embed_url:match("^https?://([^/]+)/") or ""):lower()
    ludo.logError("Aeon: this video is embedded from " .. host
        .. ", which Ludo cannot resolve (no Vimeo plugin; the youtube plugin "
        .. "accepts music.youtube.com only)")
end

return plugin
