-- blerp.lua
--
-- Ludo plugin for Blerp soundbites.
-- Ported from yt-dlp blerp.py (BlerpIE).
--
-- A single public GraphQL query returns the soundbite, including its mp3:
--     POST https://api.blerp.com/graphql
--     { operationName: "webBitePageGetBite", query, variables: { _id } }
--
-- Only the fields this plugin needs are requested, rather than upstream's full
-- fragment; the API returns exactly what is asked for.

local plugin = { name = "Blerp", version = "20261206", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local QUERY = [[
query webBitePageGetBite($_id: MongoID!) {
  web {
    biteById(_id: $_id) {
      _id
      title
      userKeywords
      audio { mp3 { url } }
      ownerObject { _id username }
    }
  }
}]]

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "blerp.com" and host ~= "www.blerp.com" then return false end
    return url:match("^https?://[^/]+/soundbites/([%w]+)") ~= nil
end

function plugin.process(url)
    local audio_id = url:match("/soundbites/([%w]+)")
    if not audio_id then
        ludo.logError("Blerp: could not extract the soundbite id from " .. url)
        return
    end

    ludo.logInfo("Blerp: fetching soundbite " .. audio_id)

    local payload = json.encode({
        operationName = "webBitePageGetBite",
        query = QUERY,
        variables = { _id = audio_id },
    })

    local body, status = http.post("https://api.blerp.com/graphql", payload, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
        headers = {
            ["Content-Type"] = "application/json",
            Accept = "application/json",
            Origin = "https://blerp.com",
            Referer = "https://blerp.com/",
        },
    })
    if status ~= 200 then
        ludo.logError("Blerp: GraphQL HTTP " .. tostring(status))
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok or type(data) ~= "table" then
        ludo.logError("Blerp: could not parse the GraphQL response")
        return
    end
    if type(data.errors) == "table" and #data.errors > 0 then
        local first = data.errors[1]
        ludo.logError("Blerp: API error: "
            .. tostring(type(first) == "table" and first.message or first))
        return
    end

    local bite = data.data and data.data.web and data.data.web.biteById
    if type(bite) ~= "table" then
        ludo.logError("Blerp: soundbite " .. audio_id .. " not found")
        return
    end

    local audio_url = bite.audio and bite.audio.mp3 and bite.audio.mp3.url
    if type(audio_url) ~= "string" or not audio_url:match("^https?://") then
        ludo.logError("Blerp: no mp3 URL in the response")
        return
    end

    local title = bite.title or ("blerp_" .. audio_id)
    local owner = type(bite.ownerObject) == "table" and bite.ownerObject.username or nil
    ludo.logInfo("Blerp: \"" .. tostring(title) .. "\""
        .. (owner and (" by " .. tostring(owner)) or ""))

    local fname = safe_name(title) .. ".mp3"
    local id, dl_status, output = ludo.newDownload(
        audio_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
        { Referer = "https://blerp.com/" })
    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Blerp: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Blerp: queued (HEAD blocked) → " .. tostring(output or fname))
    else
        ludo.logError("Blerp: preflight HTTP " .. tostring(dl_status))
    end
    return id
end

return plugin
