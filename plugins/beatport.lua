-- beatport.lua
--
-- Ludo plugin for Beatport track pages.
-- Ported from yt-dlp beatport.py (BeatportIE).
--
-- The page embeds `window.Playables = {...}` with a `tracks` array. Each track
-- carries a `preview` table keyed by container ("mp3", "mp4"), each with a url.
-- Only previews are exposed — full tracks are purchase-gated.

local plugin = { name = "Beatport", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- Brace-match the object after `window.Playables =`.
local function extract_playables(html)
    local _, pe = html:find("window%.Playables%s*=%s*")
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
    if host ~= "beatport.com" and host ~= "www.beatport.com" and host ~= "pro.beatport.com" then
        return false
    end
    -- /track/<slug>/<numeric id>
    return url:match("^https?://[^/]+/track/[^/?#]+/%d+") ~= nil
end

function plugin.process(url)
    local display_id, track_id = url:match("/track/([^/?#]+)/(%d+)")
    if not track_id then
        ludo.logError("Beatport: could not extract the track id from " .. url)
        return
    end

    ludo.logInfo("Beatport: fetching track " .. track_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if status ~= 200 then
        ludo.logError("Beatport: page HTTP " .. tostring(status))
        return
    end

    local playables = extract_playables(body)
    if not playables or type(playables.tracks) ~= "table" then
        ludo.logError("Beatport: could not read window.Playables")
        return
    end

    -- Find the matching track by numeric id.
    local track
    for _, t in ipairs(playables.tracks) do
        if type(t) == "table" and tonumber(t.id) == tonumber(track_id) then
            track = t
            break
        end
    end
    if not track then
        ludo.logError("Beatport: track " .. track_id .. " not in Playables")
        return
    end

    -- "Artist, Artist - Name (Mix)"
    local artists = {}
    for _, a in ipairs(track.artists or {}) do
        if type(a) == "table" and a.name then artists[#artists + 1] = a.name end
    end
    local title = table.concat(artists, ", ")
    if title ~= "" then title = title .. " - " end
    title = title .. tostring(track.name or ("track " .. track_id))
    if type(track.mix) == "string" and track.mix ~= "" then
        title = title .. " (" .. track.mix .. ")"
    end
    ludo.logInfo("Beatport: \"" .. title .. "\"")

    -- Prefer the mp4 preview, then mp3.
    local preview = track.preview or {}
    local chosen_ext, chosen
    for _, ext in ipairs({ "mp4", "mp3" }) do
        local info = preview[ext]
        if type(info) == "table" and type(info.url) == "string" and info.url ~= "" then
            chosen_ext, chosen = ext, info.url
            break
        end
    end

    if not chosen then
        ludo.logError("Beatport: no preview URL for track " .. track_id)
        return
    end

    ludo.logInfo("Beatport: saving the " .. chosen_ext .. " preview "
        .. "(full tracks are purchase-only)")

    local fname = safe_name(title, 100) .. "." .. chosen_ext
    local id, dl_status, output = ludo.newDownload(
        chosen, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://www.beatport.com/" })
    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Beatport: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Beatport: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Beatport: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
