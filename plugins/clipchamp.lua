-- clipchamp.lua
-- Ludo plugin for Clipchamp shared videos.
-- Ported from yt-dlp clipchamp.py (ClipchampIE).
--
-- Clipchamp stores exports on Cloudflare Stream. The share page's Next.js
-- payload gives the storage location and the stream path; the player iframe
-- may name a customer subdomain. Only `cf_stream` storage is handled — any
-- other backend is reported rather than guessed at.

local plugin = { name = "Clipchamp", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local DEFAULT_SUBDOMAIN = "customer-2ut9yn3y6fta1yxe"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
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

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "clipchamp.com" and host ~= "www.clipchamp.com" then return false end
    return url:match("^https?://[^/]+/watch/[%w%-]+") ~= nil
end

function plugin.process(url)
    local video_id = url:match("/watch/([%w%-]+)")
    if not video_id then
        ludo.logError("Clipchamp: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("Clipchamp: fetching " .. video_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Clipchamp: page HTTP " .. tostring(status))
        return
    end

    local nd = next_data(body)
    local data = nd and nd.props and nd.props.pageProps and nd.props.pageProps.video
    if type(data) ~= "table" then
        ludo.logError("Clipchamp: could not read the video payload from the page")
        return
    end

    local storage = data.storage_location
    if storage ~= "cf_stream" then
        ludo.logError("Clipchamp: unsupported storage location \""
            .. tostring(storage) .. "\" (only cf_stream is implemented)")
        return
    end

    local path = data.download_url
    if type(path) ~= "string" or path == "" then
        ludo.logError("Clipchamp: no download path in the payload")
        return
    end

    -- The player iframe may name the customer subdomain; otherwise use the
    -- default observed on Clipchamp's player.
    local iframe, istatus = http.get("https://iframe.cloudflarestream.com/" .. path, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Referer = url },
    })
    local subdomain = DEFAULT_SUBDOMAIN
    if istatus == 200 then
        local discovered = iframe:match('customer%-domain%-prefix%s*=%s*["\']([%w%-]+)["\']')
        if discovered and discovered ~= "" then subdomain = discovered end
    end

    local title = (type(data.project) == "table" and data.project.project_name)
        or ("clipchamp " .. video_id)
    ludo.logInfo("Clipchamp: \"" .. tostring(title) .. "\" using " .. subdomain)

    local manifest = string.format("https://%s.cloudflarestream.com/%s/manifest/video.m3u8",
        subdomain, path)

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok_dl, result = m3u8.download(manifest, ludo.getOutputDirectory(), fname,
        { Referer = "https://clipchamp.com/" })
    if ok_dl then
        ludo.logSuccess("Clipchamp: saved → " .. tostring(result or fname))
    else
        ludo.logError("Clipchamp: HLS download failed: " .. tostring(result))
    end
end

return plugin
