-- archiveorg.lua
--
-- Ludo plugin for Internet Archive (archive.org) items.
-- Ported from yt-dlp archiveorg.py (ArchiveOrgIE).
--
-- Two sources are combined:
--   1. The embeddable player (archive.org/embed/<id>) carries a <play-av>
--      element whose `playlist` attribute is HTML-escaped JSON. That is the
--      only place playlist entries and their titles are demarcated.
--   2. The metadata API (archive.org/metadata/<id>) lists every file with its
--      format, dimensions and size.
--
-- A URL may name a single item (/details/<id>) or one file inside it
-- (/details/<id>/<file name>). Single-entry items download straight away;
-- multi-entry items queue one download per entry.
--
-- The upstream extractor also collects subtitle tracks; Ludo has no way to
-- attach subtitles to a queued download, so they are skipped.

local plugin = { name = "Internet Archive", version = "20261205", creator = "Ludo" }

local json = json or require("json")
local TIMEOUT = 60
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

-- Extensions archive.org serves as real media (yt-dlp KNOWN_EXTENSIONS).
local KNOWN_EXT = {}
for _, e in ipairs({
    -- video
    "3g2", "3gp", "f4v", "mk3d", "divx", "mpg", "ogv", "m4v", "wmv",
    "avi", "flv", "mkv", "mov", "mp4", "webm",
    -- audio
    "aac", "ape", "asf", "f4a", "f4b", "m4b", "m4r", "oga", "ogx",
    "spx", "vorbis", "wma", "weba",
    "aiff", "alac", "flac", "m4a", "mka", "mp3", "ogg", "opus", "wav",
    -- manifests
    "f4f", "f4m", "m3u8", "smil", "mpd",
}) do KNOWN_EXT[e] = true end

-- ─── helpers ────────────────────────────────────────────────────────────────

local function safe_name(s, maxlen)
    return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

local function html_unescape(s)
    if not s then return nil end
    s = s:gsub("&amp;", "&"):gsub("&lt;", "<"):gsub("&gt;", ">")
         :gsub("&quot;", '"'):gsub("&#39;", "'"):gsub("&apos;", "'")
         :gsub("&#x27;", "'"):gsub("&#x2F;", "/"):gsub("&nbsp;", " ")
    s = s:gsub("&#(%d+);", function(n)
        n = tonumber(n)
        if n and n < 128 then return string.char(n) end
        return ""
    end)
    s = s:gsub("&#[xX](%x+);", function(h)
        local n = tonumber(h, 16)
        if n and n < 128 then return string.char(n) end
        return ""
    end)
    return s
end

-- urllib.parse.unquote_plus: '+' becomes a space, then %XX is decoded.
local function unquote_plus(s)
    if not s then return nil end
    s = s:gsub("%+", " ")
    s = http.url_decode(s)
    return s
end

-- Percent-encode a path, keeping '/' so subdirectory file names stay intact
-- (mirrors urllib.parse.quote with its default safe='/').
local function quote_path(s)
    return (tostring(s or ""):gsub("[^%w%-_%.~/]", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end

-- Pull the playlist JSON out of the <play-av> element in the embed page.
local function extract_playlist(html)
    if type(html) ~= "string" then return nil end
    local tag = html:match("<play%-av[^>]*>")
    if not tag then return nil end
    local raw = tag:match('playlist="([^"]*)"') or tag:match("playlist='([^']*)'")
    if not raw then return nil end
    local ok, data = pcall(json.decode, html_unescape(raw))
    if ok and type(data) == "table" then return data end
    return nil
end

local function download_url(identifier, name)
    return "https://archive.org/download/" .. identifier .. "/" .. quote_path(name)
end

-- Rank a format: originals beat derivatives, then resolution, then size.
local function format_score(f)
    local score = (f.source == "original") and 100000000 or 0
    score = score + (tonumber(f.height) or 0) * 1000
    score = score + (tonumber(f.width) or 0)
    score = score + math.floor((tonumber(f.filesize) or 0) / 1048576)
    return score
end

-- ─── extraction ─────────────────────────────────────────────────────────────

local function extract(identifier, entry_id)
    -- 1. Playlist entries from the embed player.
    local embed, embed_status = http.get("https://archive.org/embed/" .. identifier, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if embed_status ~= 200 then
        return nil, "embed page HTTP " .. tostring(embed_status)
    end
    local playlist = extract_playlist(embed)
    if not playlist then
        return nil, "could not read the embed player playlist"
    end

    local entries = {}
    for _, p in ipairs(playlist) do
        local orig = p.orig
        if orig and (not entry_id or orig == entry_id) then
            entries[orig] = {
                orig = orig,
                track = p.title,
                artist = p.artist,
                formats = {},
            }
        end
    end

    -- 2. Files + metadata from the metadata API.
    local meta_body, meta_status = http.get("https://archive.org/metadata/" .. identifier, {
        user_agent = UA, timeout = TIMEOUT, follow_redirects = true,
    })
    if meta_status ~= 200 then
        return nil, "metadata HTTP " .. tostring(meta_status)
    end
    local ok, meta = pcall(json.decode, meta_body)
    if not ok or type(meta) ~= "table" then
        return nil, "metadata JSON decode failed"
    end

    local m = meta.metadata or {}
    local title = m.title
    identifier = m.identifier or identifier

    for _, f in ipairs(meta.files or {}) do
        if type(f) == "table" then
            local entry = entries[f.name]
            if not entry and f.original then entry = entries[f.original] end

            if entry then
                local ext = f.name and f.name:match("%.([%w]+)$")
                ext = ext and ext:lower()
                -- Private originals are only served to logged-in accounts;
                -- there is no account support, so skip them.
                if ext and KNOWN_EXT[ext] and not f.private then
                    entry.formats[#entry.formats + 1] = {
                        url = download_url(identifier, f.name),
                        format = f.format,
                        width = tonumber(f.width),
                        height = tonumber(f.height),
                        filesize = tonumber(f.size),
                        source = f.source,
                        title = f.title,
                        length = f.length,
                        track = f.track,
                        album = f.album,
                    }
                end
            end
        end
    end

    -- Keep only entries that actually resolved to a downloadable format.
    local list = {}
    for _, entry in pairs(entries) do
        if #entry.formats > 0 then
            table.sort(entry.formats, function(a, b)
                return format_score(a) > format_score(b)
            end)
            list[#list + 1] = entry
        end
    end
    if #list == 0 then
        return nil, "no downloadable media (private, restricted, or unsupported files)"
    end

    return { identifier = identifier, title = title, entries = list }
end

-- ─── plugin interface ───────────────────────────────────────────────────────

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    local host = (url:match("^https?://([^/]+)/") or ""):lower()
    if host ~= "archive.org" and host ~= "www.archive.org" then return false end
    return url:match("^https?://[^/]+/details/") ~= nil
        or url:match("^https?://[^/]+/embed/") ~= nil
end

function plugin.process(url)
    local raw_id = url:match("^https?://[^/]+/details/([^?#]+)")
        or url:match("^https?://[^/]+/embed/([^?#]+)")
    if not raw_id then
        ludo.logError("Archive.org: could not parse item id from " .. url)
        return
    end

    -- Split "<identifier>/<entry file>" so a specific file can be requested.
    local decoded = unquote_plus(raw_id)
    local identifier, entry_id = decoded:match("^([^/]+)/(.+)$")
    if not identifier then
        identifier, entry_id = decoded, nil
    end

    ludo.logInfo("Archive.org: item " .. identifier
        .. (entry_id and (" (file: " .. entry_id .. ")") or ""))

    local data, err = extract(identifier, entry_id)
    if not data then
        ludo.logError("Archive.org: " .. tostring(err))
        return
    end

    if data.title then
        ludo.logInfo("Archive.org: \"" .. tostring(data.title) .. "\"")
    end

    local outdir = ludo.getOutputDirectory()
    local queued, total = 0, #data.entries
    if total > 1 then
        ludo.logInfo("Archive.org: " .. total .. " entries, queuing each...")
    end

    for i, entry in ipairs(data.entries) do
        local best = entry.formats[1]
        local base = entry.track
            or (entry.orig and entry.orig:gsub("%.[%w]+$", ""))
            or ("entry_" .. i)
        local ext = best.url:match("%.([%w]+)$") or "bin"
        local fname = safe_name(base) .. "." .. ext
        if total > 1 then
            fname = string.format("%02d - %s", i, fname)
        end

        local id, status, output = ludo.newDownload(
            best.url, outdir, ludo.DOWNLOAD_NOW, fname,
            { Referer = "https://archive.org/details/" .. data.identifier })

        if type(id) == "number" and id > 0 then
            queued = queued + 1
            local note = ""
            if status == 403 then
                note = " (CDN blocked HEAD probe)"
            elseif status ~= 200 and status ~= 206 and status ~= 0 then
                note = " (preflight HTTP " .. tostring(status) .. ")"
            end
            ludo.logInfo("Archive.org: queued "
                .. (total > 1 and (i .. "/" .. total) or "1/1")
                .. note .. " → " .. tostring(output or fname))
        else
            ludo.logError("Archive.org: could not queue " .. fname
                .. " (id=" .. tostring(id) .. ", preflight=" .. tostring(status) .. ")")
        end
    end

    if queued > 0 then
        ludo.logSuccess("Archive.org: queued " .. queued .. "/" .. total
            .. " file(s) from " .. data.identifier)
    else
        ludo.logError("Archive.org: no files could be queued from " .. identifier)
    end
end

return plugin
