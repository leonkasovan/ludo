-- bilibili.lua
-- Ludo plugin for downloading Bilibili (B站) videos.
-- Ported from yt-dlp bilibili.py extractor (BiliBiliIE).
-- Handles: www.bilibili.com/video/BV... and /video/av...

local plugin = { name = "Bilibili", version = "20250501", creator = "opencode" }
local json = json or require("json")

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"

local function safe_name(s)
    return (s or ""):gsub("[\\/:*?\"<>|]", "_"):sub(1, 80)
end

-- Extract an embedded JS JSON assignment (e.g. window.__INITIAL_STATE__ = {...})
-- by brace-matching from the first '{' after `key`.
local function extract_json(html, key)
    local pat = key:gsub("%-", "%%-") .. "%s*=%s*"
    local _, pe = html:find(pat)
    if not pe then return nil end
    local start = html:find("{", pe + 1)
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
                    if ok then return val end
                    return nil
                end
            end
        end
    end
    return nil
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    if url:match("^https?://bilibili%.com/video/") then return true end
    if url:match("^https?://www%.bilibili%.com/video/") then return true end
    if url:match("^https?://bilibili%.com/festival/.*bvid=") then return true end
    if url:match("^https?://www%.bilibili%.com/festival/.*bvid=") then return true end
    -- Bangumi (番剧): episode, season and media pages.
    -- Mirrors BiliBiliBangumiIE / BiliBiliBangumiSeasonIE / BiliBiliBangumiMediaIE.
    if url:match("^https?://[^/]*bilibili%.com/bangumi/play/ep%d+") then return true end
    if url:match("^https?://[^/]*bilibili%.com/bangumi/play/ss%d+") then return true end
    if url:match("^https?://[^/]*bilibili%.com/bangumi/media/md%d+") then return true end
    return false
end

-- ─── Bangumi (番剧) support ─────────────────────────────────────────────────
-- Ported from BiliBiliBangumiIE / BiliBiliBangumiSeasonIE / BiliBiliBangumiMediaIE.

-- GET a Bilibili JSON API endpoint, returning the decoded table or nil.
local function get_api_json(api_url, referer)
    local body, status = http.get(api_url, {
        user_agent = UA, timeout = TIMEOUT,
        headers = {
            Referer = referer or "https://www.bilibili.com/",
            ["Accept-Language"] = "zh-CN,zh;q=0.9,en;q=0.8",
        },
    })
    if status ~= 200 then return nil, "HTTP " .. tostring(status) end
    local ok, data = pcall(json.decode, body)
    if not ok then return nil, "JSON decode failed" end
    return data
end

-- Return one self-contained media URL, or nil plus an unsupported reason.
--
-- Only a single-fragment progressive MP4 (durl) is complete: MediaFire-style
-- fragment lists are separate MP4 chunks that must be concatenated, and DASH
-- exposes video and audio as independent renditions. Ludo has no muxer, so
-- picking one DASH stream would silently save a video with no audio, and
-- picking one durl fragment would save a truncated file. Both are reported
-- instead of queued.
local function pick_complete_media(info)
    if type(info) ~= "table" then return nil, "no play info" end

    local durl = info.durl
    if type(durl) == "table" and #durl > 0 then
        if #durl > 1 then
            return nil, string.format(
                "media is split into %d MP4 fragments that need concatenation", #durl)
        end
        local only = durl[1]
        local u = type(only) == "table" and only.url or only
        if type(u) == "string" and u ~= "" then return u end
        return nil, "durl entry has no url"
    end

    local dash = info.dash
    if type(dash) == "table" then
        if type(dash.video) == "table" and #dash.video > 0 then
            return nil, "only separate DASH video and audio streams are available, "
                .. "which need muxing"
        end
        return nil, "DASH data present but no video streams"
    end

    return nil, "neither durl nor DASH data in the play info"
end

-- Episode page (bangumi/play/ep<N>): one download for the requested episode.
local function process_episode(url)
    local episode_id = url:match("bangumi/play/ep(%d+)")
    if not episode_id then
        ludo.logError("Bilibili: could not extract episode id from " .. url)
        return
    end
    ludo.logInfo("Bilibili: bangumi episode " .. episode_id)

    local page_body, page_status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT,
        headers = { Referer = "https://www.bilibili.com/", ["Accept-Language"] = "zh-CN,zh;q=0.9" },
    })
    if page_status == 200 then
        if page_body:find("您所在的地区无法观看本片") then
            ludo.logError("Bilibili: this bangumi is geo-restricted")
            return
        end
        if page_body:find("正在观看预览，大会员免费看全片") then
            ludo.logError("Bilibili: this episode is for premium members only")
            return
        end
    end

    -- Prefer playurlSSRData embedded in the page, else the API.
    local play_info = page_body and extract_json(page_body, "playurlSSRData")
    if not play_info then
        local api = "https://api.bilibili.com/pgc/player/web/v2/playurl?fnval=12240&ep_id="
            .. episode_id
        play_info = select(1, get_api_json(api, url))
    end
    if type(play_info) ~= "table" then
        ludo.logError("Bilibili: could not get play info for episode " .. episode_id)
        return
    end

    -- Normalise the three known response shapes (see yt-dlp comment).
    local status_code = play_info.code
    if play_info.raw then play_info = play_info.raw end
    if play_info.data then play_info = play_info.data end
    if status_code == nil then status_code = play_info.code end
    if play_info.result then play_info = play_info.result end

    local video_info = play_info.video_info or {}
    ludo.logInfo("Bilibili: \"" .. tostring(video_info.title or ("episode " .. episode_id)) .. "\"")

    local video_url, reason = pick_complete_media(video_info)
    if not video_url then
        if status_code == -10403 then
            ludo.logError("Bilibili: this episode is for premium members only")
        else
            ludo.logError("Bilibili: no self-contained stream for episode "
                .. episode_id .. ": " .. tostring(reason))
        end
        return
    end

    -- Episode metadata from the season API (title + ordered episode number).
    local season = get_api_json("https://api.bilibili.com/pgc/view/web/season?ep_id=" .. episode_id, url)
    local bangumi = season and season.result
    local title = video_info.title or ("Bilibili episode " .. episode_id)
    local episode_number = nil
    if type(bangumi) == "table" then
        local function scan(list)
            if type(list) ~= "table" then return end
            for idx, ep in ipairs(list) do
                if type(ep) == "table" then
                    if tostring(ep.id) == episode_id then
                        episode_number = tonumber(ep.title) or idx
                        if type(ep.long_title) == "string" and ep.long_title ~= "" then
                            title = safe_name(title .. " " .. ep.long_title)
                        end
                    end
                end
            end
        end
        scan(bangumi.episodes)
        if type(bangumi.section) == "table" then
            for _, sec in ipairs(bangumi.section) do
                if type(sec) == "table" then scan(sec.episodes) end
            end
        end
    end

    ludo.logInfo("Bilibili: \"" .. title .. "\""
        .. (episode_number and (" (ep " .. episode_number .. ")") or ""))

    local fname = safe_name(title) .. ".mp4"
    local _, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = url }
    )
    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Bilibili: queued → " .. (output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Bilibili: queued (HEAD blocked) → " .. (output or fname))
    else
        ludo.logError("Bilibili: preflight HTTP " .. tostring(dl_status))
    end
end

-- Queue a season's episodes through the URL pipeline (ludo.addURL), so each
-- episode runs this plugin's own episode path. Non-blocking by design.
local function enqueue_season(season_id, referer, label)
    local data, err = get_api_json(
        "https://api.bilibili.com/pgc/web/season/section?season_id=" .. season_id, referer)
    if not data then
        ludo.logError("Bilibili: season info failed: " .. tostring(err))
        return
    end
    local episodes = data.result and data.result.main_section and data.result.main_section.episodes
    if type(episodes) ~= "table" or #episodes == 0 then
        ludo.logError("Bilibili: no episodes found for " .. label)
        return
    end

    ludo.logInfo("Bilibili: " .. label .. " has " .. #episodes .. " episodes, queueing...")
    local queued = 0
    for _, ep in ipairs(episodes) do
        local ep_id = ep.id
        if ep_id and ep.share_url then
            local target = "https://www.bilibili.com/bangumi/play/ep" .. tostring(ep_id)
            if ludo.addURL and ludo.addURL(target) then
                queued = queued + 1
            end
        end
    end
    if queued > 0 then
        ludo.logSuccess("Bilibili: queued " .. queued .. "/" .. #episodes
            .. " episodes from " .. label)
    else
        ludo.logError("Bilibili: could not queue episodes from " .. label)
    end
end

-- Season page (bangumi/play/ss<N>): expand to every episode.
local function process_season(url)
    local season_id = url:match("bangumi/play/ss(%d+)")
    if not season_id then
        ludo.logError("Bilibili: could not extract season id from " .. url)
        return
    end
    ludo.logInfo("Bilibili: bangumi season " .. season_id)
    enqueue_season(season_id, url, "season ss" .. season_id)
end

-- Media page (bangumi/media/md<N>): resolve its season, then expand episodes.
local function process_media(url)
    local media_id = url:match("bangumi/media/md(%d+)")
    if not media_id then
        ludo.logError("Bilibili: could not extract media id from " .. url)
        return
    end

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT,
        headers = { Referer = "https://www.bilibili.com/", ["Accept-Language"] = "zh-CN,zh;q=0.9" },
    })
    if status ~= 200 then
        ludo.logError("Bilibili: failed to fetch media page (HTTP " .. tostring(status) .. ")")
        return
    end
    local state = extract_json(body, "window.__INITIAL_STATE__")
    local media_info = state and state.mediaInfo
    local season_id = media_info and media_info.season_id
    if not season_id then
        ludo.logError("Bilibili: could not find season id on media page md" .. media_id)
        return
    end
    ludo.logInfo("Bilibili: media md" .. media_id .. " → season " .. tostring(season_id))
    enqueue_season(tostring(season_id), url, "media md" .. media_id)
end

function plugin.process(url)
    -- Bangumi (番剧) pages use a different extraction path.
    if url:match("bangumi/play/ep%d+") then return process_episode(url) end
    if url:match("bangumi/play/ss%d+") then return process_season(url) end
    if url:match("bangumi/media/md%d+") then return process_media(url) end

    -- Fetch the video page
    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT,
        headers = { ["Accept-Language"] = "zh-CN,zh;q=0.9,en;q=0.8", Referer = "https://www.bilibili.com/" },
    })
    if status ~= 200 then
        ludo.logError("Bilibili: failed to fetch page (HTTP " .. tostring(status) .. ")")
        return
    end

    -- Extract __INITIAL_STATE__ JSON for metadata (uses the hoisted helper)
    local init_state = extract_json(body, "window.__INITIAL_STATE__")
    if not init_state then
        ludo.logError("Bilibili: could not extract __INITIAL_STATE__ from page")
        return
    end

    local video_data = init_state.videoData or init_state.videoInfo
    if not video_data or type(video_data) ~= "table" then
        ludo.logError("Bilibili: no video data in page")
        return
    end

    local bvid = video_data.bvid
    local title = video_data.title or ("Bilibili " .. (bvid or "video"))
    local cid = video_data.cid
    local pages = video_data.pages
    local uploader = init_state.upData and init_state.upData.name or nil

    if not cid then
        -- Explicitly check for nil; allow cid = 0 (valid page cid)
        ludo.logError("Bilibili: could not extract cid")
        return
    end

    ludo.logInfo("Bilibili: \"" .. title .. "\"" .. (uploader and (" by " .. uploader) or ""))

    -- Try __playinfo__ first (embedded video formats)
    local play_info = extract_json(body, "window.__playinfo__")
    if play_info and type(play_info.data) == "table" then
        play_info = play_info.data
    elseif play_info and type(play_info) == "table" and play_info.code then
        -- play_info is the root
    else
        -- Fetch from API
        ludo.logInfo("Bilibili: fetching play info from API...")
        local api_url = "https://api.bilibili.com/x/player/playurl?bvid=" .. bvid
            .. "&cid=" .. tostring(cid) .. "&fnval=16&qn=112&platform=web"
        local api_body, api_status = http.get(api_url, {
            user_agent = UA, timeout = TIMEOUT,
            headers = { Referer = "https://www.bilibili.com/" },
        })
        if api_status == 200 then
            local ok, api_data = pcall(json.decode, api_body)
            if ok and api_data.data then
                play_info = api_data.data
            end
        end
    end

    if not play_info then
        ludo.logError("Bilibili: could not get play info")
        return
    end

    local video_url, reason = pick_complete_media(play_info)
    if not video_url then
        ludo.logError("Bilibili: no self-contained stream: " .. tostring(reason))
        return
    end

    local fname = safe_name(title) .. ".mp4"
    local _, dl_status, output = ludo.newDownload(
        video_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://www.bilibili.com/" }
    )

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Bilibili: queued → " .. (output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Bilibili: queued (HEAD blocked) → " .. (output or fname))
    else
        ludo.logError("Bilibili: preflight HTTP " .. tostring(dl_status))
    end
end

return plugin
