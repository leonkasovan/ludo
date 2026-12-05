-- youku.lua
-- Ludo plugin for downloading 优酷 (Youku) videos.
-- Ported from yt-dlp youku.py extractor.
-- Handles: v.youku.com/v_show/id_VID, player.youku.com/player.php/sid/VID,
--          play.tudou.com/v_show/id_VID

local plugin = { name = "Youku", version = "20250501", creator = "opencode" }
local json = json or require("json")

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"

local function safe_name(s)
    return (s or ""):gsub("[\\/:*?\"<>|]", "_"):sub(1, 80)
end

-- Generate __ysuid cookie value: timestamp + 3 random letters
local function generate_ysuid()
    local ts = tostring(os.time())
    local letters = ""
    for _ = 1, 3 do
        letters = letters .. string.char(math.random(65, 90))
    end
    return ts .. letters
end

-- Map stream_type to format name (mirrors yt-dlp)
local function format_name(st)
    local map = {
        ["3gp"] = "h6", ["3gphd"] = "h5", ["flv"] = "h4", ["flvhd"] = "h4",
        ["mp4"] = "h3", ["mp4hd"] = "h3", ["mp4hd2"] = "h4", ["mp4hd3"] = "h4",
        ["hd2"] = "h2", ["hd3"] = "h1",
    }
    return map[st]
end

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    if url:match("^https?://v%.youku%.com/v_show/id_") then return true end
    if url:match("^https?://play(er)%.youku%.com/player%.php/sid/") then return true end
    if url:match("^https?://play%.tudou%.com/v_show/id_") then return true end
    if url:match("^https?://video%.tudou%.com/v/") then return true end
    if url:match("^youku:[A-Za-z0-9]+") then return true end
    -- Show playlist (YoukuShowIE).
    if url:match("^https?://list%.youku%.com/show/id_[%w]+%.html") then return true end
    return false
end

-- Read one field out of the `PageConfig` JavaScript object literal.
--
-- PageConfig is JS, not JSON: keys may be bare and values may be quoted or a
-- bare number ({showid: 12345}). Strict json.decode rejects all of that, which
-- previously left the URL slug in place as the show id.
--
-- The key is anchored so `other_showid` cannot satisfy a lookup for `showid`.
local function page_config_field(src, field)
    local ok, parsed = pcall(json.decode, src)
    if ok and type(parsed) == "table" and parsed[field] ~= nil then
        return tostring(parsed[field])
    end

    -- Key must start at a boundary (start of string, or after { or ,) and be
    -- either bare or quoted, followed by ':'. The value may be a quoted string
    -- or a bare number.
    local key_body = "[\"']?" .. field .. "[\"']?%s*:"
    local s, e = src:find("[{,]%s*" .. key_body)
    local value_start
    if s then
        value_start = e
    else
        local e2 = src:find("^%s*" .. key_body)
        if e2 then value_start = e2 end
    end
    if not value_start then return nil end

    local rest = src:sub(value_start + 1)
    local v = rest:match('^%s*"([^"]*)"')
        or rest:match("^%s*'([^']*)'")
        or rest:match("^%s*(%d+)")
    if v and v ~= "" then return v end
    return nil
end


local function process_show(url)
    local show_id = url:match("list%.youku%.com/show/id_([%w]+)%.html")
    if not show_id then
        ludo.logError("Youku: could not extract show id from " .. url)
        return
    end
    ludo.logInfo("Youku: show playlist " .. show_id)

    local body, status = http.get(url, {
        user_agent = UA, timeout = TIMEOUT,
        headers = { Referer = "https://www.youku.com/" },
    })
    if status ~= 200 then
        ludo.logError("Youku: failed to fetch show page (HTTP " .. tostring(status) .. ")")
        return
    end

    -- PageConfig carries the canonical showid used by the module endpoints.
    -- The URL slug is only a fallback: without the canonical id the listing
    -- endpoints can resolve a different (or missing) show.
    local config_json = body:match("var%s+PageConfig%s*=%s*({.-});")
    local showid = show_id
    if config_json then
        local canonical = page_config_field(config_json, "showid")
        if canonical then
            showid = canonical
        else
            ludo.logInfo("Youku: PageConfig has no showid, falling back to the URL slug")
        end
    end

    local base = "https://list.youku.com"
    local paths, seen = {}, {}

    -- Inner HTML of the first <tag> element with the exact class token, using
    -- balanced-tag matching so nested elements of the same kind do not end the
    -- scan early. Returns nil when no such element exists.
    local function element_by_class(html, tag, cls)
        local open_end
        local pos = 1
        while true do
            local _, tag_end, attrs = html:find("<" .. tag .. "(%s[^>]*)>", pos)
            if not tag_end then return nil end
            local _, classes = attrs:match("%sclass%s*=%s*([\"'])(.-)%1")
            if classes then
                for token in classes:gmatch("%S+") do
                    if token == cls then
                        open_end = tag_end
                        break
                    end
                end
            end
            if open_end then break end
            pos = tag_end + 1
        end

        local start = open_end + 1
        local depth = 1
        pos = start
        while true do
            local next_open = html:find("<" .. tag, pos, true)
            local next_close = html:find("</" .. tag, pos, true)
            if not next_close then return nil end
            if next_open and next_open < next_close then
                -- Only a real tag boundary counts (<div>, <div …, not <divx).
                local boundary = html:sub(next_open + #tag + 1, next_open + #tag + 1)
                if boundary == ">" or boundary == "/" or boundary:match("%s") then
                    depth = depth + 1
                end
                pos = next_open + #tag + 1
            else
                depth = depth - 1
                if depth == 0 then return html:sub(start, next_close - 1) end
                pos = next_close + #tag + 2
            end
        end
    end

    -- Collect episode links from a listing fragment.
    --
    -- The listing page is a full HTML document: navigation, headers and
    -- adverts all carry <a href> too. Only the episode grid is meaningful, so
    -- the scan is scoped to its container (p-drama-grid or p-drama-half-row),
    -- matching YoukuShowIE._extract_entries.
    local function add_links(html)
        if type(html) ~= "string" then return end

        local grid = element_by_class(html, "div", "p-drama-grid")
            or element_by_class(html, "div", "p-drama-half-row")
        if not grid then
            ludo.logInfo("Youku: no episode grid in this listing page")
            return
        end

        for href in grid:gmatch('<a[^>]+href="([^"]+)"') do
            -- Navigation anchors inside the grid (#, javascript:) are not files.
            if href ~= "" and href:sub(1, 1) ~= "#"
                and not href:match("^javascript:") then
                if not seen[href] then
                    seen[href] = true
                    table.insert(paths, href)
                end
            end
        end
    end

    -- Fetch one JSONP listing page and return its `html` field, or nil.
    local function fetch_listing(endpoint, query)
        local api = base .. endpoint .. "?id=" .. http.url_encode(showid) .. "&" .. query
            .. "&callback=cb"
        local page, st = http.get(api, {
            user_agent = UA, timeout = TIMEOUT,
            headers = { Referer = url },
        })
        if st ~= 200 then return nil, "HTTP " .. tostring(st) end
        -- Strip the JSONP wrapper: cb({...});
        local payload = page:match("^%s*cb%((.*)%)%s*;?%s*$")
        if not payload then return nil, "not JSONP" end
        local ok, data = pcall(json.decode, payload)
        if not ok then return nil, "JSON decode failed" end
        return data and data.html, nil
    end

    local first_page, err = fetch_listing("/show/module", "tab=showInfo")
    if not first_page then
        ludo.logError("Youku: failed to fetch episode list: " .. tostring(err))
        return
    end
    add_links(first_page)

    -- The first reload id duplicates the initial page; skip it.
    local first_reload = first_page:match('<div[^>]+id="(reload_%d+)')
    for reload_id in first_page:gmatch('<li[^>]+data%-id="([^"]+)">') do
        if reload_id ~= first_reload then
            local page_html = select(1, fetch_listing("/show/episode", "stage=" .. http.url_encode(reload_id)))
            add_links(page_html)
        end
    end

    if #paths == 0 then
        ludo.logError("Youku: no episodes found in show " .. show_id)
        return
    end

    ludo.logInfo("Youku: " .. #paths .. " episodes found, queueing...")
    local queued = 0
    for _, href in ipairs(paths) do
        local target = href
        if target:sub(1, 2) == "//" then target = "https:" .. target end
        if ludo.addURL and ludo.addURL(target) then queued = queued + 1 end
    end
    if queued > 0 then
        ludo.logSuccess("Youku: queued " .. queued .. "/" .. #paths .. " episodes from show " .. show_id)
    else
        ludo.logError("Youku: could not queue episodes from show " .. show_id)
    end
end

function plugin.process(url)
    if url:match("list%.youku%.com/show/id_") then return process_show(url) end

    -- Extract video ID
    local video_id = url:match("id_([A-Za-z0-9]+)")
        or url:match("sid/([A-Za-z0-9]+)")
        or url:match("youku:([A-Za-z0-9]+)")
    if not video_id then
        ludo.logError("Youku: could not extract video ID")
        return
    end

    ludo.logInfo("Youku: processing " .. video_id)

    -- Fetch cna from log.mmstat.com (ETag header)
    local _, _, hdrs = http.get("https://log.mmstat.com/eg.js", {
        user_agent = UA, timeout = TIMEOUT,
        headers = { Referer = "http://www.youku.com/" },
    })
    local cna = ""
    local etag_key = nil
    for k, v in pairs(hdrs or {}) do
        if k:lower() == "etag" then etag_key = k end
    end
    if etag_key then
        cna = hdrs[etag_key]:gsub('"', "")
    end
    if cna == "" then
        ludo.logInfo("Youku: mmstat did not return etag, using fallback")
        cna = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
    end

    ludo.logInfo("Youku: cna=" .. cna)

    -- Build API request params
    local params = {}
    params["vid"] = video_id
    params["ccode"] = "0564"
    params["client_ip"] = "192.168.1.1"
    params["utid"] = cna
    params["client_ts"] = tostring(os.time())

    -- Build query string
    local qparts = {}
    for k, v in pairs(params) do
        qparts[#qparts + 1] = http.url_encode(k) .. "=" .. http.url_encode(tostring(v))
    end
    local query_str = table.concat(qparts, "&")

    -- Call the ups API
    local api_url = "https://ups.youku.com/ups/get.json?" .. query_str
    local body, status = http.get(api_url, {
        user_agent = UA, timeout = TIMEOUT,
        headers = {
            Referer = url,
            ["Accept-Language"] = "zh-CN,zh;q=0.9",
        },
    })
    if status ~= 200 then
        ludo.logError("Youku: API request failed (HTTP " .. tostring(status) .. ")")
        return
    end

    local ok, data = pcall(json.decode, body)
    if not ok then
        ludo.logError("Youku: failed to parse API response")
        return
    end

    -- Check for errors
    local err = data.data and data.data.error
    if err then
        local note = err.note or ("error code " .. tostring(err.code))
        if note:find("版权") or note:find("copyright") then
            ludo.logError("Youku: video is geo-restricted to China")
        elseif note:find("私密") or note:find("private") then
            ludo.logError("Youku: video is private")
        else
            ludo.logError("Youku: " .. note)
        end
        return
    end

    local video_info = data.data and data.data.video
    local streams = data.data and data.data.stream
    if not video_info or not streams then
        ludo.logError("Youku: no video data in response")
        return
    end

    local title = video_info.title or ("Youku " .. video_id)
    local uploader = video_info.username
    local duration = tonumber(video_info.seconds)
    local thumbnail = video_info.logo

    ludo.logInfo("Youku: \"" .. title .. "\""
        .. (uploader and (" by " .. uploader) or "")
        .. (duration and (" (" .. tostring(duration) .. "s)") or ""))

    -- Collect HLS stream URLs, skip tail segments
    local hls_formats = {}
    for _, stream in ipairs(streams) do
        if stream.channel_type ~= "tail" and stream.m3u8_url then
            table.insert(hls_formats, {
                url = stream.m3u8_url,
                format_id = format_name(stream.stream_type) or stream.stream_type,
                height = tonumber(stream.height) or 0,
                width = tonumber(stream.width) or 0,
                filesize = tonumber(stream.size) or 0,
            })
        end
    end

    if #hls_formats == 0 then
        ludo.logError("Youku: no playable streams found")
        return
    end

    -- Sort by height descending (best quality first)
    table.sort(hls_formats, function(a, b) return a.height > b.height end)
    local best = hls_formats[1]

    ludo.logInfo("Youku: selected " .. (best.format_id or tostring(best.height) .. "p"))

    local m3u8 = dofile("plugins/m3u8.lua")
    local fname = safe_name(title) .. ".mp4"
    local hdrs = { Referer = "https://www.youku.com/" }
    local ok_dl, result = m3u8.download(best.url, ludo.getOutputDirectory(), fname, hdrs)
    if ok_dl then
        ludo.logSuccess("Youku: saved → " .. (result or fname))
    else
        ludo.logError("Youku: download failed: " .. tostring(result))
    end
end

return plugin
