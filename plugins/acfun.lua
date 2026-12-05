-- acfun.lua
--
-- Ludo plugin for AcFun (acfun.cn).
-- Ported from yt-dlp acfun.py (AcFunVideoIE, AcFunBangumiIE).
--
-- The page embeds the whole video model as a JS object:
--     window.videoInfo   = {...}   (regular /v/ac<id> videos)
--     window.bangumiData = {...}   (bangumi/aa<id> episodes)
-- and, for bangumi, an episode list in window.bangumiList = {...}.
-- Each variant carries `ksPlayJson`: a JSON string of the DASH adaptation set
-- whose representations are HLS URLs.
--
-- A video may have several parts (videoList). A URL ending in _2 selects part 2.

local plugin = { name = "AcFun", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Brace-matched extraction of `<var> = {...}` from page HTML.
local function extract_js_object(html, var_name)
    local _, pe = html:find(var_name .. "%s*=%s*{")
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

-- Resolve ksPlayJson into a list of HLS URLs with their dimensions.
local function play_urls(video_info)
    local out = {}
    if type(video_info) ~= "table" then return out end
    local play = video_info.ksPlayJson
    if type(play) ~= "string" then return out end
    local ok, parsed = pcall(json.decode, play)
    if not ok or type(parsed) ~= "table" then return out end
    local set = parsed.adaptationSet
    local reps = type(set) == "table" and set[1] and set[1].representation or nil
    for _, rep in ipairs(reps or {}) do
        if type(rep) == "table" and type(rep.url) == "string" then
            out[#out + 1] = {
                url = rep.url,
                height = tonumber(rep.height) or 0,
                width = tonumber(rep.width) or 0,
                bitrate = tonumber(rep.avgBitrate) or 0,
            }
        end
    end
    return out
end

local function download_hls(hls_url, title, referer)
    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local ok, result = m3u8.download(hls_url, ludo.getOutputDirectory(), fname,
        { Referer = referer or "https://www.acfun.cn/" })
    if ok then
        ludo.logSuccess("AcFun: saved → " .. tostring(result or fname))
    else
        ludo.logError("AcFun: HLS download failed: " .. tostring(result))
    end
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "www.acfun.cn" and host ~= "acfun.cn" then return false end
    return url:match("^https?://[^/]+/v/ac[%d_]+") ~= nil
        or url:match("^https?://[^/]+/bangumi/aa[%d_]+") ~= nil
end

function plugin.process(url)
    -- ── Bangumi episodes ─────────────────────────────────────────────────
    local bg_id = url:match("/bangumi/(aa[%d_]+)")
    if bg_id then
        local ac_idx = url:match("[?&]ac=(%d+)")
        local video_id = bg_id .. (ac_idx and ("__" .. ac_idx) or "")
        ludo.logInfo("AcFun: bangumi " .. video_id)

        local body, status = http.get(url, {
            user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        })
        if status ~= 200 then
            ludo.logError("AcFun: page HTTP " .. tostring(status))
            return
        end

        local bangumi = extract_js_object(body, "window%.bangumiData")
        if not bangumi then
            ludo.logError("AcFun: could not read window.bangumiData")
            return
        end

        local info = ac_idx and bangumi.hlVideoInfo or bangumi.currentVideoInfo
        local title = ac_idx and (type(info) == "table" and info.title)
            or bangumi.showTitle or ("acfun " .. video_id)
        -- For non-preview episodes append the episode label when present.
        if not ac_idx and bangumi.title and bangumi.showTitle then
            title = tostring(bangumi.showTitle) .. " " .. tostring(bangumi.title)
        end

        local urls = play_urls(info)
        if #urls == 0 then
            ludo.logError("AcFun: no playable representations in bangumiData")
            return
        end
        table.sort(urls, function(a, b)
            if a.height ~= b.height then return a.height > b.height end
            return a.bitrate > b.bitrate
        end)
        ludo.logInfo("AcFun: \"" .. tostring(title) .. "\" ("
            .. (urls[1].height > 0 and (urls[1].height .. "p") or "auto") .. ")")
        return download_hls(urls[1].url, title, url)
    end

    -- ── Regular videos ───────────────────────────────────────────────────
    local raw_id = url:match("/v/ac([%d_]+)")
    if not raw_id then
        ludo.logError("AcFun: could not extract video id from " .. url)
        return
    end
    ludo.logInfo("AcFun: video ac" .. raw_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("AcFun: page HTTP " .. tostring(status))
        return
    end

    local info = extract_js_object(body, "window%.videoInfo")
    if not info or type(info.currentVideoInfo) ~= "table" then
        ludo.logError("AcFun: could not read window.videoInfo")
        return
    end

    local title = info.title or ("acfun " .. raw_id)
    -- Multi-part videos: append "Pnn <part title>" for the selected part.
    local current = info.currentVideoInfo.id
    if current and type(info.videoList) == "table" and #info.videoList > 1 then
        for idx, v in ipairs(info.videoList) do
            if type(v) == "table" and v.id == current then
                title = string.format("%s P%02d %s", tostring(title), idx, tostring(v.title or ""))
                break
            end
        end
    end

    local urls = play_urls(info.currentVideoInfo)
    if #urls == 0 then
        ludo.logError("AcFun: no playable representations in videoInfo")
        return
    end
    table.sort(urls, function(a, b)
        if a.height ~= b.height then return a.height > b.height end
        return a.bitrate > b.bitrate
    end)
    ludo.logInfo("AcFun: \"" .. tostring(title) .. "\" ("
        .. (urls[1].height > 0 and (urls[1].height .. "p") or "auto") .. ")")
    return download_hls(urls[1].url, title, url)
end

return plugin
