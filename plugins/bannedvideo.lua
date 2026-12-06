-- bannedvideo.lua
--
-- Ludo plugin for banned.video (Infowars).
-- Ported from yt-dlp bannedvideo.py (BannedVideoIE).
--
-- One public GraphQL query returns the video record:
--     POST https://api.infowarsmedia.com/graphql
--     { operationName: "GetVideoAndComments", query, variables: { id } }
--     → data.getVideo { title, directUrl, streamUrl, ... }
--
-- directUrl is a progressive MP4; streamUrl an HLS playlist. Only the video
-- fields are requested — upstream also pulls comments, which Ludo has no use
-- for.

local plugin = { name = "banned.video", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local QUERY = [[
query GetVideoAndComments($id: String!) {
  getVideo(id: $id) {
    title
    summary
    directUrl
    streamUrl
    live
    largeImage
    videoDuration
    createdAt
    playCount
    tags { name }
    channel { _id title }
  }
}]]

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "banned.video" and host ~= "www.banned.video" then return false end
    return url:match("^https?://[^/]+/watch%?id=([%da-fA-F]+)") ~= nil
end

function plugin.process(url)
    local video_id = url:match("[?&]id=([%da-fA-F]+)")
    if not video_id then
        ludo.logError("banned.video: could not extract the video id from " .. url)
        return
    end

    ludo.logInfo("banned.video: fetching " .. video_id)

    local payload = json.encode({
        variables = { id = video_id },
        operationName = "GetVideoAndComments",
        query = QUERY,
    })

    local body, status = http.post("https://api.infowarsmedia.com/graphql", payload, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = {
            ["Content-Type"] = "application/json; charset=utf-8",
            Accept = "application/json",
            Origin = "https://banned.video",
        },
    })
    if status ~= 200 then
        ludo.logError("banned.video: GraphQL HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("banned.video: could not parse the GraphQL response")
        return
    end

    local video = data.data and data.data.getVideo
    if type(video) ~= "table" then
        ludo.logError("banned.video: video " .. video_id .. " not found")
        return
    end

    -- Upstream slices the trailing character off the title; that is specific to
    -- their data, so trim whitespace only.
    local title = (type(video.title) == "string" and video.title or ("banned " .. video_id))
        :gsub("^%s+", ""):gsub("%s+$", "")
    if title == "" then title = "banned " .. video_id end

    ludo.logInfo("banned.video: \"" .. title .. "\""
        .. (video.live and " (live)" or ""))

    local outdir = ludo.getOutputDirectory()
    local fname = safe_name(title) .. ".mp4"

    local direct = type(video.directUrl) == "string" and video.directUrl
    if direct and direct:match("^https?://") then
        local id, dl_status, output = ludo.newDownload(
            direct, outdir, ludo.DOWNLOAD_NOW, fname,
            { Referer = "https://banned.video/" })
        if dl_status == 200 or dl_status == 206 or dl_status == 0 then
            ludo.logSuccess("banned.video: queued → " .. tostring(output or fname))
        elseif dl_status == 403 then
            ludo.logSuccess("banned.video: queued (HEAD blocked) → " .. tostring(output or fname))
        else
            ludo.logError("banned.video: preflight HTTP " .. tostring(dl_status))
        end
        return id
    end

    local stream = type(video.streamUrl) == "string" and video.streamUrl
    if stream and stream:match("^https?://") then
        local m3u8 = dofile("plugins/m3u8.lua")
        local ok_dl, result = m3u8.download(stream, outdir, fname,
            { Referer = "https://banned.video/" })
        if ok_dl then
            ludo.logSuccess("banned.video: saved → " .. tostring(result or fname))
        else
            ludo.logError("banned.video: HLS download failed: " .. tostring(result))
        end
        return
    end

    ludo.logError("banned.video: no direct or stream URL in the record")
end

return plugin
