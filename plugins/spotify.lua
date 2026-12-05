-- spotify.lua
--
-- Ludo plugin for Spotify tracks, episodes, albums, playlists, shows and artists.
--
-- ════════════════════════════════════════════════════════════════════════════
--  DATA FLOW  (traced for
--              https://open.spotify.com/track/6hc7iMGL2pJOM54WFDZH3k )
-- ════════════════════════════════════════════════════════════════════════════
--
--  1. open.spotify.com/track/<id>
--        HTTP 200, ~190 KB — but it is a pure JavaScript shell.
--        <title> is only "Spotify – Web Player"; there is no og:title,
--        og:audio or preview_url anywhere in the HTML. Scraping it is futile.
--
--  2. open.spotify.com/embed/<kind>/<id>          <-- THE payload source
--        HTTP 200, server-side rendered Next.js. A
--          <script id="__NEXT_DATA__" type="application/json">
--        block carries everything:
--          props.pageProps.state.data.entity  ->  the item
--        Entity shapes observed:
--          track    : name, artists[], duration, audioPreview.url, visualIdentity
--          episode  : title, subtitle(show), audioPreview.url (podcast clip)
--          album    : title, subtitle(artist), trackList[] each w/ audioPreview
--          playlist : title, subtitle(curator), trackList[]
--          show     : title, subtitle, trackList[]
--        The same block also carries settings.session.accessToken.
--
--  3. audioPreview.url  ->  https://p.scdn.co/mp3-preview/<hash>
--        Plain unauthenticated GET: 200, audio/mpeg, Accept-Ranges: bytes.
--        This is the asset this plugin downloads.
--
--  IMPORTANT — PREVIEWS ONLY
--        For the target track the preview is 246 073 bytes (~15-20 s) while
--        the song runs 199 s. Full-length audio is NOT obtainable:
--        spclient storage-resolve hands back a signed audio4-fa.scdn.co URL
--        that answers 404, because playback is Widevine-DRM and Premium
--        entitlement gated. Every other token route is closed too:
--          - open.spotify.com/get_access_token -> 403 URL Blocked (Varnish)
--          - open.spotify.com/api/token        -> 400 Unauthorized (TOTP)
--          - api.spotify.com/v1/tracks/<id>    -> 403 not registered
--          - api-partner.spotify.com/pathfinder-> 400 (needs persisted hash)
--        The newer Web Player HAR confirms that the HTTP 206 media ranges are
--        encrypted MP4: the init segment contains pssh/enca/tenc boxes, and the
--        player requests a Widevine audio license. The capture has no preview
--        request. Use the public embed instead of replaying captured requests.
--        This plugin saves the preview clip plus a metadata sidecar.
--
-- ════════════════════════════════════════════════════════════════════════════
--  AUTHENTICATION (optional)
-- ════════════════════════════════════════════════════════════════════════════
--  The preview needs no cookie. Cookies do make the embed render as a logged-in
--  session (`isAnonymous: false`), giving correct regional catalogue and
--  per-user playability.
--
--  Export Spotify cookies in Netscape (cookies.txt) format and save as
--      plugins/spotify_cookie.txt, relative to Ludo's working directory.
--  <OutputDirectory>/spotify_cookies.txt is also accepted as a fallback.
--
--  The only cookie that matters is `sp_dc` (HttpOnly, .spotify.com).
--
-- ════════════════════════════════════════════════════════════════════════════

local plugin = {
    name    = "Spotify",
    version = "20261204",
    creator = "Ludo",
}

local DESKTOP_UA      = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"
local REQUEST_TIMEOUT = 30

-- Cap how many previews we queue for a collection (album/playlist/show).
local MAX_COLLECTION_ITEMS = 50

local json = json or require("json")

-- ─── small helpers ──────────────────────────────────────────────────────────

-- Windows/MinGW file APIs mangle non-ASCII path bytes (UTF-8 gets
-- double-encoded, e.g. U+2019 -> "â€™"), so filenames are kept ASCII.
-- The metadata sidecar keeps the original Unicode text intact.
local ASCII_MAP = {
    ["\226\128\153"] = "'",  -- ’
    ["\226\128\152"] = "'",  -- ‘
    ["\226\128\156"] = '"',  -- “
    ["\226\128\157"] = '"',  -- ”
    ["\226\128\147"] = "-",  -- –
    ["\226\128\148"] = "-",  -- —
    ["\226\128\166"] = "...", -- …
    ["\195\169"] = "e", ["\195\168"] = "e",  -- é è
    ["\195\161"] = "a", ["\195\160"] = "a",  -- á à
    ["\195\173"] = "i", ["\195\179"] = "o", ["\195\186"] = "u",
    ["\195\177"] = "n", ["\195\188"] = "u", ["\195\164"] = "a",
    ["\195\182"] = "o", ["\195\159"] = "ss",
    ["\195\137"] = "E",  -- É
    ["\195\129"] = "A", ["\195\141"] = "I",  -- Á Í
    ["\195\147"] = "O", ["\195\154"] = "U",  -- Ó Ú
    ["\195\156"] = "U", ["\195\132"] = "A",  -- Ü Ä
    ["\195\150"] = "O", ["\195\145"] = "N",  -- Ö Ñ
    ["\194\160"] = " ",  -- no-break space (Spotify separates artist names with it)
    ["\226\128\137"] = " ", ["\226\128\175"] = " ", -- thin / narrow no-break space
}

local function safe_name(s, maxlen)
    maxlen = maxlen or 80
    s = s or ""
    for utf8_seq, ascii in pairs(ASCII_MAP) do
        s = s:gsub(utf8_seq, ascii)
    end
    s = s:gsub("[\\/:*?\"<>|]", "_")   -- filesystem-unsafe
    s = s:gsub("[^\32-\126]", "")        -- drop any remaining non-ASCII
    s = s:gsub("%s+", " ")
    s = s:gsub("^%s+", ""):gsub("%s+$", "")
    -- truncate on a word boundary, then strip trailing punctuation
    if #s > maxlen then
        s = s:sub(1, maxlen)
        s = s:gsub("%s+%S*$", "")
        s = s:gsub("[%s%-_,%.%(%)%[%]]+$", "")
    end
    if s == "" then s = "spotify" end
    return s
end

-- Balanced-brace JSON object extractor: locates `pattern`, then walks chars
-- tracking brace depth and string state, so nested objects and braces inside
-- string values are handled correctly.
local function extract_json_object(text, pattern)
    if not text then return nil end
    local _, pe = text:find(pattern)
    if not pe then return nil end
    local start = text:find("{", pe + 1)
    if not start then return nil end
    local depth, in_str, escaped = 0, false, false
    for i = start, #text do
        local c = text:sub(i, i)
        if escaped then
            escaped = false
        elseif c == "\\" and in_str then
            escaped = true
        elseif c == '"' then
            in_str = not in_str
        elseif not in_str then
            if c == "{" then
                depth = depth + 1
            elseif c == "}" then
                depth = depth - 1
                if depth == 0 then
                    local ok, val = pcall(json.decode, text:sub(start, i))
                    if ok then return val end
                    return nil
                end
            end
        end
    end
    return nil
end

local function fmt_duration(ms)
    if type(ms) ~= "number" or ms <= 0 then return nil end
    local total = math.floor(ms / 1000)
    return ("%d:%02d"):format(math.floor(total / 60), total % 60)
end

-- JSON `null` decodes to a truthy, non-indexable userdata sentinel
-- (cjson.null), not to nil. Every table/field read must therefore go through
-- these accessors, otherwise indexing a null object raises
-- "attempt to index field 'x' (a userdata value)".
local JSON_NULL = json.null

local function is_null(v)
    return v == nil or (JSON_NULL ~= nil and v == JSON_NULL)
end

-- Safely read obj[key] as a table; nil unless it is a real table.
local function tbl(obj, key)
    if type(obj) ~= "table" then return nil end
    local v = obj[key]
    if is_null(v) or type(v) ~= "table" then return nil end
    return v
end

-- Safely read obj[key] as a string; nil unless it is a non-empty string.
local function str(obj, key)
    if type(obj) ~= "table" then return nil end
    local v = obj[key]
    if is_null(v) or type(v) ~= "string" or v == "" then return nil end
    return v
end

-- Safely read obj[key] as a number; nil unless it is a real number.
local function num(obj, key)
    if type(obj) ~= "table" then return nil end
    local v = obj[key]
    if is_null(v) or type(v) ~= "number" then return nil end
    return v
end

-- Safely read obj[key] as a boolean; nil unless it is a real boolean.
local function bool(obj, key)
    if type(obj) ~= "table" then return nil end
    local v = obj[key]
    if is_null(v) or type(v) ~= "boolean" then return nil end
    return v
end

-- Largest image from a visualIdentity.image array.
local function pick_visual_image(images)
    if type(images) ~= "table" then return nil end
    local best, best_area = nil, -1
    for _, img in ipairs(images) do
        local url = str(img, "url")
        if url then
            local area = (num(img, "maxWidth") or 0) * (num(img, "maxHeight") or 0)
            if area > best_area then best, best_area = url, area end
        end
    end
    return best
end

-- Best URL out of a {sources = {{url=...,width=...,height=...}}} block.
local function pick_sources(cover)
    local sources = tbl(cover, "sources")
    if sources then
        local best, best_side = nil, -1
        for _, s in ipairs(sources) do
            local url = str(s, "url")
            if url then
                local side = (num(s, "width") or 0) * (num(s, "height") or 0)
                if side > best_side then best, best_side = url, side end
            end
        end
        if best then return best end
    end
    return str(cover, "url")
end

-- Cover for any entity shape (visualIdentity / coverArt / relatedEntityCoverArt).
local function pick_cover(entity)
    local vi = tbl(entity, "visualIdentity")
    if vi then
        local cv = pick_visual_image(tbl(vi, "image"))
        if cv then return cv end
    end

    local from_cover = pick_sources(tbl(entity, "coverArt"))
    if from_cover then return from_cover end

    return pick_sources(tbl(entity, "relatedEntityCoverArt"))
end

-- ─── URL parsing ────────────────────────────────────────────────────────────

local KIND_PATH = {
    track    = "track",
    album    = "album",
    playlist = "playlist",
    episode  = "episode",
    show     = "show",
    artist   = "artist",
}

-- Collections expose a trackList of individually downloadable previews.
-- NOTE: the branch is chosen from the *entity* type returned by the embed,
-- not from the URL kind: a /show/<id> embed actually returns an episode
-- entity, and /artist/ has no audio at all.
local COLLECTION_KINDS = { album = true, playlist = true }

-- Returns kind, id — tolerates ?si= trackers, /intl-xx/ prefixes, /embed/
-- and spotify: URIs.
local function parse_spotify_id(url)
    if type(url) ~= "string" then return nil end

    local kind, id = url:match("^spotify:(%a+):([%w]+)$")
    if kind and KIND_PATH[kind] then return kind, id end

    for _, pat in ipairs({
        "spotify%.com/intl%-%a+/%a+/(%a+)/([%w]+)",
        "spotify%.com/embed/(%a+)/([%w]+)",
        "spotify%.com/(%a+)/([%w]+)",
    }) do
        kind, id = url:match(pat)
        if kind and KIND_PATH[kind] then return kind, id end
    end

    return nil
end

-- ─── cookie handling ────────────────────────────────────────────────────────

local function cookie_path(outdir)
    for _, path in ipairs({
        "plugins/spotify_cookie.txt",
        outdir .. "/spotify_cookies.txt",
    }) do
        local f = io.open(path, "r")
        if f then
            f:close()
            local cookie = http.read_cookie(path, "sp_dc")
            if cookie and cookie ~= "" then return path end
            ludo.logInfo("Spotify: no sp_dc cookie in " .. path)
        end
    end
    return nil
end

-- ─── fetch + parse ──────────────────────────────────────────────────────────

local function fetch_embed(kind, id, cookies)
    local path = KIND_PATH[kind] or "track"
    local embed_url = ("https://open.spotify.com/embed/%s/%s"):format(path, id)

    ludo.logInfo("Spotify: fetching " .. embed_url)

    local body, status = http.get(embed_url, {
        user_agent       = DESKTOP_UA,
        timeout          = REQUEST_TIMEOUT,
        follow_redirects = not cookies,
        cookies          = cookies,
    })

    if status ~= 200 then
        ludo.logError(("Spotify: HTTP %s fetching embed page"):format(tostring(status)))
        return nil
    end

    local data = extract_json_object(body, '<script id="__NEXT_DATA__"')
    if not data then
        ludo.logError("Spotify: could not locate __NEXT_DATA__ payload")
        return nil
    end

    local page_props = tbl(tbl(data, "props"), "pageProps")
    if not page_props then
        ludo.logError("Spotify: embed payload has no pageProps")
        return nil
    end

    -- Spotify serves HTTP 200 with a "Page not found" payload for removed
    -- or non-embeddable items (e.g. albums with no embed page).
    local state = tbl(page_props, "state")
    if num(page_props, "status") == 404 or not state then
        ludo.logError("Spotify: embed unavailable ("
            .. (str(page_props, "title") or "page not found") .. ")")
        return nil
    end

    local data_tbl = tbl(state, "data")
    if not tbl(data_tbl, "entity") then
        ludo.logError("Spotify: embed payload has no state.data.entity")
        return nil
    end

    return state
end

-- Normalise the main entity into `meta`.
local function build_meta(entity, kind, id)
    local title = str(entity, "name") or str(entity, "title")
    if not title then return nil end

    -- Artist/author resolution differs per entity type:
    --   track    -> artists[]            (album under .album.name)
    --   album    -> subtitle             (the artist)
    --   playlist -> subtitle / authors[] (the curator)
    --   episode  -> subtitle             (the show)
    local function join_names(list)
        if type(list) ~= "table" then return nil end
        local names = {}
        for _, a in ipairs(list) do
            local n = str(a, "name")
            if n then names[#names + 1] = n end
        end
        if #names > 0 then return table.concat(names, ", ") end
        return nil
    end

    local artist = join_names(tbl(entity, "artists"))
        or join_names(tbl(entity, "authors"))
        or str(entity, "subtitle")
        or str(tbl(entity, "album"), "name")
        or "Spotify"

    local release = str(tbl(entity, "releaseDate"), "isoString")
    local year = release and release:match("^(%d%d%d%d)") or nil
    local duration_ms = num(entity, "duration")

    return {
        kind        = kind,
        id          = id,
        uri         = str(entity, "uri"),
        title       = title,
        artist      = artist,
        album       = str(tbl(entity, "album"), "name"),
        year        = year,
        release     = release,
        duration_ms = duration_ms,
        duration    = fmt_duration(duration_ms),
        explicit    = bool(entity, "isExplicit") == true,
        playable    = bool(entity, "isPlayable") ~= false,
        play_reason = str(entity, "playabilityReason"),
        cover_url   = pick_cover(entity),
        preview_url = str(tbl(entity, "audioPreview"), "url"),
    }
end

-- Extract downloadable entries from a collection's trackList.
-- Mirrors `meta` but keyed for per-item downloads.
local function collection_items(entity, collection_name)
    local items = {}
    local list = tbl(entity, "trackList")
    if not list then return items end

    for _, t in ipairs(list) do
        local url = str(tbl(t, "audioPreview"), "url")
        local title = str(t, "title") or str(t, "name")
        if url and title then
            local duration_ms = num(t, "duration")
            items[#items + 1] = {
                title       = title,
                artist      = str(t, "subtitle") or collection_name,
                duration_ms = duration_ms,
                duration    = fmt_duration(duration_ms),
                explicit    = bool(t, "isExplicit") == true,
                playable    = bool(t, "isPlayable") ~= false,
                play_reason = str(t, "playabilityReason"),
                preview_url = url,
                uri         = str(t, "uri"),
            }
        end
    end

    return items
end

-- ─── output ─────────────────────────────────────────────────────────────────

local function write_json_file(path, doc)
    local ok, encoded = pcall(json.encode, doc)
    if not ok or not encoded then return nil end
    local f = io.open(path, "w")
    if not f then return nil end
    f:write(encoded)
    f:close()
    return path
end

local function write_metadata_file(meta, outdir)
    if not outdir then return nil end
    local base = safe_name(meta.artist .. " - " .. meta.title, 100)
    local doc = {
        kind         = meta.kind,
        id           = meta.id,
        uri          = meta.uri,
        title        = meta.title,
        artist       = meta.artist,
        album        = meta.album,
        year         = meta.year,
        release_date = meta.release,
        duration_ms  = meta.duration_ms,
        duration     = meta.duration,
        explicit     = meta.explicit,
        preview_only = true,
        cover_url    = meta.cover_url,
        preview_url  = meta.preview_url,
        source       = "https://open.spotify.com/"
            .. (KIND_PATH[meta.kind] or "track") .. "/" .. meta.id,
    }
    return write_json_file(outdir .. "/" .. base .. ".spotify.json", doc)
end

-- Queue one preview download, returning the ludo download id.
local function queue_preview(audio_url, filename, outdir)
    local dl_id, status, output = ludo.newDownload(
        audio_url, outdir, ludo.DOWNLOAD_NOW, filename, {
            ["Referer"] = "https://open.spotify.com/",
        })

    -- 403 on the preflight HEAD is normal for CDN-hosted media; queue anyway.
    if status == 200 or status == 206 or status == 0 or status == 403 then
        ludo.logSuccess("Spotify: queued " .. tostring(output or filename))
    else
        ludo.logError(("Spotify: download preflight HTTP %s for %s")
            :format(tostring(status), filename))
    end
    return dl_id
end

-- ─── plugin interface ───────────────────────────────────────────────────────

function plugin.validate(url)
    if type(url) ~= "string" then return false end
    if not url:match("^https?://") and not url:match("^spotify:") then return false end
    local kind, id = parse_spotify_id(url)
    if not kind or not id then return false end
    if #id < 10 then return false end
    return true
end

function plugin.process(url)
    local kind, id = parse_spotify_id(url)
    if not kind or not id then
        ludo.logError("Spotify: unrecognised URL: " .. tostring(url))
        return nil
    end

    -- Use the optional cookie jar only for the embed request, not for downloads.
    local outdir = ludo.getOutputDirectory()
    local ck = cookie_path(outdir)
    if not ck then
        ludo.logInfo("Spotify: no Spotify session cookie, continuing anonymously")
    end

    local state = fetch_embed(kind, id, ck)
    if not state then return nil end

    local entity = tbl(tbl(state, "data"), "entity")

    -- Trust the entity's own type over the URL kind (see COLLECTION_KINDS).
    local entity_type = str(entity, "type")
    if entity_type and KIND_PATH[entity_type] then kind = entity_type end

    local meta = build_meta(entity, kind, id)
    if not meta then
        ludo.logError("Spotify: could not parse entity metadata")
        return nil
    end

    ludo.logInfo(("Spotify: %s — %s (%s%s)")
        :format(meta.title, meta.artist,
                meta.duration or "collection", meta.explicit and ", explicit" or ""))

    -- ── Single-item kinds (track / episode / artist) ────────────────────
    if not COLLECTION_KINDS[kind] then
        if not meta.playable then
            ludo.logError("Spotify: item not playable ("
                .. tostring(meta.play_reason or "unknown") .. ")")
            return nil
        end

        if not meta.preview_url then
            ludo.logError("Spotify: no audio preview available for this "
                .. kind .. " (Spotify exposes no clip for it)")
            return nil
        end

        ludo.logInfo("Spotify: full audio is DRM-protected; saving the "
            .. (meta.duration and ("preview clip (track runs " .. meta.duration .. ")")
                or "preview clip"))

        local base = safe_name(meta.artist .. " - " .. meta.title, 100)
        local dl_id = queue_preview(meta.preview_url, base .. ".mp3", outdir)

        local sidecar = write_metadata_file(meta, outdir)
        if sidecar then
            ludo.logInfo("Spotify: metadata written to " .. sidecar)
        end
        if meta.cover_url then
            ludo.logInfo("Spotify: cover art: " .. meta.cover_url)
        end
        return dl_id
    end

    -- ── Collections (album / playlist / show) ───────────────────────────
    local items = collection_items(entity, meta.artist)
    if #items == 0 then
        ludo.logError("Spotify: no playable previews found in this " .. kind)
        return nil
    end

    local total = #items
    local limit = math.min(total, MAX_COLLECTION_ITEMS)
    if total > limit then
        ludo.logInfo(("Spotify: %d entries found, queuing the first %d")
            :format(total, limit))
    else
        ludo.logInfo(("Spotify: %d entries in this %s"):format(total, kind))
    end

    local page = safe_name(meta.title, 60)
    local last_id = nil
    for i = 1, limit do
        local it = items[i]
        if it.playable and it.preview_url then
            local filename = safe_name(
                ("%02d - %s - %s"):format(i, it.artist, it.title), 120) .. ".mp3"
            last_id = queue_preview(it.preview_url, filename, outdir)
        else
            ludo.logInfo(("Spotify: skipping #%02d %s (not playable)")
                :format(i, tostring(it.title)))
        end
    end

    -- Sidecar describing the collection and its entries.
    local doc = {
        kind         = meta.kind,
        id           = meta.id,
        uri          = meta.uri,
        title        = meta.title,
        artist       = meta.artist,
        year         = meta.year,
        preview_only = true,
        cover_url    = meta.cover_url,
        source       = "https://open.spotify.com/" .. (KIND_PATH[kind] or "track")
            .. "/" .. meta.id,
        entries      = {},
    }
    for i = 1, limit do
        local it = items[i]
        doc.entries[#doc.entries + 1] = {
            index       = i,
            title       = it.title,
            artist      = it.artist,
            duration    = it.duration,
            duration_ms = it.duration_ms,
            explicit    = it.explicit,
            preview_url = it.preview_url,
            uri         = it.uri,
        }
    end
    local sidecar = write_json_file(outdir .. "/" .. page .. ".spotify.json", doc)
    if sidecar then
        ludo.logInfo("Spotify: metadata written to " .. sidecar)
    end

    return last_id
end

return plugin
