-- clyp.lua
--
-- Ludo plugin for Clyp audio clips.
-- Ported from yt-dlp clyp.py (ClypIE).
--
--   https://api.clyp.it/<id>[?token=…]  →  { Title, Description, Duration,
--                                             DateCreated, OggUrl, Mp3Url,
--                                             SecureOggUrl, SecureMp3Url }
-- An optional `token` query parameter on the page URL must be forwarded to the
-- API for private clips.

local plugin = { name = "Clyp", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "clyp.it" and host ~= "www.clyp.it" then return false end
    return url:match("^https?://[^/]+/([%w]+)") ~= nil
end

function plugin.process(url)
    local audio_id = url:match("^https?://[^/]+/([%w]+)")
    if not audio_id then
        ludo.logError("Clyp: could not extract the audio id from " .. url)
        return
    end

    -- A token on the page URL authorises private clips; pass it through.
    local token = url:match("[?&]token=([^&#]+)")
    local api = "https://api.clyp.it/" .. audio_id
    if token then api = api .. "?token=" .. token end

    ludo.logInfo("Clyp: fetching " .. audio_id)

    local body, status = http.get(api, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = { Accept = "application/json", Referer = "https://clyp.it/" },
    })
    if status ~= 200 then
        ludo.logError("Clyp: API HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("Clyp: could not parse the API response")
        return
    end

    -- Prefer the secure (https) URLs, then the plain ones.
    local candidates = {
        { key = "SecureMp3Url",  ext = "mp3"  },
        { key = "SecureOggUrl",  ext = "ogg"  },
        { key = "Mp3Url",        ext = "mp3"  },
        { key = "OggUrl",        ext = "ogg"  },
    }
    local chosen_url, chosen_ext
    for _, c in ipairs(candidates) do
        local u = data[c.key]
        if type(u) == "string" and u:match("^https?://") then
            chosen_url, chosen_ext = u, c.ext
            break
        end
    end

    if not chosen_url then
        ludo.logError("Clyp: no audio URL in the API response")
        return
    end

    local title = data.Title or ("clyp_" .. audio_id)
    ludo.logInfo("Clyp: \"" .. tostring(title) .. "\""
        .. (type(data.Duration) == "number" and
            (" (" .. string.format("%.1f", data.Duration) .. "s)") or "")
        .. (data.Description and (" — " .. tostring(data.Description):sub(1, 80)) or ""))

    local fname = safe_name(title) .. "." .. chosen_ext
    local id, dl_status, output = ludo.newDownload(
        chosen_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://clyp.it/" })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Clyp: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Clyp: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Clyp: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
