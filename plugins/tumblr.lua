-- tumblr.lua
--
-- Ludo plugin for downloading videos and image sets from Tumblr posts.
-- Video extraction is ported from yt-dlp's TumblrIE
-- (yt_dlp/extractor/tumblr.py); image sets come from the post's NPF (Neue Post
-- Format) JSON, which is the only place the full image list is exposed.
--
-- IMAGE POSTS:
--   A post may carry several images. The NPF JSON keeps them in
--   <post>.trail[].content[] as type="image" blocks, ordered as the author
--   arranged them. Top-level <post>.content is usually empty even when the
--   trail holds images, so both are scanned.
--
--   Each image block carries a `media` array of resized variants
--   (75x75 .. s1280x1920). Tumblr does NOT serve anything above the largest
--   listed variant -- probing s2048x3072 or the bare filename returns 404 --
--   so the widest listed variant is genuinely the best available. Variants are
--   ranked by pixel area rather than by string length because the URL bucket
--   (s1280x1920, s640x960, ...) is a bounding box, not the real dimensions.
--
--   Blog header images (theme.headerImage*) are excluded: they are not part of
--   the post and grabbing them would download the wrong picture.
--
-- Supported URL shapes:
--   https://<blog>.tumblr.com/post/<id>[/slug]
--   https://<blog>.tumblr.com/video/<id>[/...]
--   https://<blog>.tumblr.com/<blog>/<id>            (old permalink style)
--   https://www.tumblr.com/<blog>/<id>[/slug]        (new "redpop" permalinks)
--   https://www.tumblr.com/video/<blog>/<id>[/...]
--
-- EXTRACTION STRATEGY (same order as the yt-dlp extractor):
--   1. Legacy blog API  : api.tumblr.com/v2/blog/<blog>.tumblr.com/posts?id=<id>
--                         using the classic public `api_key`. Tumblr now often
--                         answers HTTP 401 here, so this is best-effort only.
--   2. oEmbed API       : www.tumblr.com/oembed/1.0?url=... -> canonical
--                         www.tumblr.com permalink, author and the
--                         embed.tumblr.com post-iframe href.
--   3. Embed page       : embed.tumblr.com/embed/post/<t:key>/<id>/v2 -> the
--                         self-hosted <video><source src="..."> MP4/HLS plus
--                         external provider iframes (YouTube/Vimeo/...).
--   4. Post page scrape : canonical post HTML -> <meta property="og:video">,
--                         application/ld+json "contentUrl", and the modern
--                         JSON blob's "video_url" / media objects.
--
-- Tumblr self-hosts video as progressive MP4 transcodes (480p/720p/1080p) and
-- an HLS master playlist; we pick the highest-resolution MP4 and only fall back
-- to the HLS playlist when no progressive MP4 is exposed.

local plugin = {
    name    = "Tumblr",
    version = "20261205",
    creator = "opencode",
}

local json = json or require("json")

-- The well-known public Tumblr web API key (same value the extractor ships).
local TUMBLR_API_KEY = "aIcXSOoTtqrzR8L8YEIOmBeW94c3FmbSNSWAUbxsny9KKx5VFh"

local TIMEOUT = 30
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    .. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

local BASE_HEADERS = {
    ["Accept-Language"] = "en-US,en;q=0.9",
    ["Accept"]          = "text/html,application/xhtml+xml,application/json;q=0.9,*/*;q=0.8",
}

-- ─── small helpers ──────────────────────────────────────────────────────────

local function safe_name(s, maxlen)
    return (tostring(s or ""))
        :gsub("[\\/:*?\"<>|%z]", "_")
        :gsub("%s+", " ")
        :sub(1, maxlen or 80)
end

local function trim(s)
    return (tostring(s or ""):gsub("^%s+", ""):gsub("%s+$", ""))
end

-- Drop trailing separator/punctuation bytes (used after stripping title tails).
local function trim_tail(s)
    while #s > 0 do
        local last = s:sub(-1)
        if last:match("[%w%)%]%}!%?%.]") then break end
        s = s:sub(1, -2)
    end
    return trim(s)
end

local function html_unescape(s)
    if not s then return nil end
    s = s:gsub("&amp;", "&")
         :gsub("&#38;", "&")
         :gsub("&#x26;", "&")
         :gsub("&#x2F;", "/")
         :gsub("&lt;", "<")
         :gsub("&gt;", ">")
         :gsub("&quot;", "\"")
         :gsub("&#39;", "'")
         :gsub("&#x27;", "'")
         :gsub("&apos;", "'")
         :gsub("&nbsp;", " ")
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

-- Decode a JSON string literal that was embedded in HTML (\uXXXX and \/).
local function unescape_json(s)
    if not s then return nil end
    s = s:gsub("\\/", "/")
    s = s:gsub("\\u(%x%x%x%x)", function(h)
        local cp = tonumber(h, 16)
        if cp and cp < 128 then return string.char(cp) end
        return ""
    end)
    s = s:gsub('\\"', '"'):gsub("\\n", "\n"):gsub("\\t", "\t")
    return s
end

local function url_encode(s)
    return (tostring(s or ""):gsub("[^%w%-_%.~]", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end

local function url_decode(s)
    if not s then return nil end
    s = s:gsub("+", " ")
    s = s:gsub("%%(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end)
    return s
end

local function http_get(url, extra_headers)
    local headers = {}
    for k, v in pairs(BASE_HEADERS) do headers[k] = v end
    for k, v in pairs(extra_headers or {}) do headers[k] = v end
    local body, status = http.get(url, {
        user_agent       = UA,
        timeout          = TIMEOUT,
        follow_redirects = true,
        headers          = headers,
    })
    return body, status
end

local function parse_json(body)
    if type(body) ~= "string" or body == "" then return nil end
    local ok, data = pcall(json.decode, body)
    if ok and type(data) == "table" then return data end
    return nil
end

-- ─── URL parsing (mirrors TumblrIE._VALID_URL) ───────────────────────────────

-- Returns { blog = <slug>, id = <post id>, new_style = bool } or nil.
local function parse_url(url)
    if type(url) ~= "string" then return nil end

    -- Legacy blog subdomain: <blog>.tumblr.com/(post|video)/<id>[/slug]
    local blog, vid, slug = url:match("^https?://([^/?#&]+)%.tumblr%.com/post/(%d+)/?([^/?#]*)")
    if not vid then
        blog, vid, slug = url:match("^https?://([^/?#&]+)%.tumblr%.com/video/(%d+)/?([^/?#]*)")
    end
    if vid and blog and blog ~= "www" and blog ~= "assets" and blog ~= "embed" then
        return { blog = blog, id = vid, slug = (slug ~= "" and slug or nil), new_style = false }
    end

    -- New permalink style: www.tumblr.com/<blog>/<id>[/slug]  (or /video/<blog>/<id>)
    local blog2, vid2, slug2 = url:match("^https?://www%.tumblr%.com/video/([%w%-_]+)/(%d+)/?([^/?#]*)")
    if not vid2 then
        blog2, vid2, slug2 = url:match("^https?://www%.tumblr%.com/([%w%-_]+)/(%d+)/?([^/?#]*)")
    end
    if vid2 and blog2 and blog2 ~= "video" then
        return { blog = blog2, id = vid2, slug = (slug2 ~= "" and slug2 or nil), new_style = true }
    end

    return nil
end

function plugin.validate(url)
    return parse_url(url) ~= nil
end

-- ─── strategy 1: legacy blog API (best effort) ──────────────────────────────

local function try_blog_api(blog, post_id)
    local api_url = string.format(
        "https://api.tumblr.com/v2/blog/%s.tumblr.com/posts?id=%s&api_key=%s",
        blog, post_id, TUMBLR_API_KEY)
    local body, status = http_get(api_url, { ["Accept"] = "application/json" })
    if status ~= 200 then return nil end
    local data = parse_json(body)
    local posts = data and data.response and data.response.posts
    if type(posts) ~= "table" or #posts == 0 then return nil end
    return posts[1]
end

-- Pull a self-hosted video URL out of a v2 API post (legacy + NPF shapes).
local function video_from_api_post(post)
    if type(post) ~= "table" then return nil end

    -- Legacy video posts expose a top-level video_url / player list.
    local best = nil
    if type(post.video_url) == "string" and post.video_url ~= "" then
        best = { url = post.video_url, height = 0, is_hls = false, kind = "api" }
    end

    -- Newer "npf" posts put media inside content[].
    if type(post.content) == "table" then
        for _, item in ipairs(post.content) do
            if type(item) == "table" and item.type == "video" then
                local media = item.media
                if type(media) == "table" then
                    local u = media.url
                    -- media.url can itself be a table keyed by quality.
                    if type(u) == "string" and u ~= "" then
                        if not best or (u:match("%.mp4") and not best.url:match("%.mp4")) then
                            best = { url = u, height = 0, is_hls = u:match("%.m3u8") ~= nil, kind = "api" }
                        end
                    elseif type(u) == "table" then
                        for _, cand in pairs(u) do
                            if type(cand) == "string" and cand:match("%.mp4") then
                                best = { url = cand, height = 0, is_hls = false, kind = "api" }
                                break
                            end
                        end
                    end
                end
            end
        end
    end

    return best
end

-- ─── strategy 2: oEmbed ─────────────────────────────────────────────────────

local function try_oembed(url)
    local oembed_url = "https://www.tumblr.com/oembed/1.0?url=" .. url_encode(url)
    local body, status = http_get(oembed_url, { ["Accept"] = "application/json" })
    if status ~= 200 then return nil end
    local data = parse_json(body)
    if not data then return nil end
    return {
        canonical  = data.url,
        author     = data.author_name,
        author_url = data.author_url,
        html       = data.html,
    }
end

-- The oEmbed payload embeds an iframe href pointing at embed.tumblr.com.
local function embed_url_from_oembed(html)
    if type(html) ~= "string" then return nil end
    local href = html:match('data%-href="(https://embed%.tumblr%.com/[^"]+)"')
    if href then return html_unescape(href) end
    return nil
end

-- ─── page scraping ──────────────────────────────────────────────────────────

-- Collect every plausible media URL from an embed/post page.
-- Tumblr's own UI animations (the login-wall banner, spinner art, ...) are
-- served from assets.tumblr.com and appear inside a <video><source> exactly
-- like a real post video. They are page chrome, never post media.
local function is_site_asset(u)
    return u:match("^https?://assets%.tumblr%.com/") ~= nil
end

local function scrape_media(html)
    local found = {}

    local function add(u, kind)
        if type(u) ~= "string" then return end
        u = html_unescape(unescape_json(u))
        if u == "" or not u:match("^https?://") then return end
        if is_site_asset(u) then return end
        for _, f in ipairs(found) do
            if f.url == u then return end
        end
        local is_hls = u:match("%.m3u8") ~= nil
        local height = 0
        local w = u:match("_(%d+)%.mp4")
        if w then height = tonumber(w) or 0 end
        if height == 0 then
            local h = u:match("_(%d+)k?%.m3u8") or u:match("%.(%d+)p%.")
            if h then height = tonumber(h) or 0 end
        end
        found[#found + 1] = { url = u, height = height, is_hls = is_hls, kind = kind }
    end

    -- <video><source src="..."> from the self-hosted player.
    for src in html:gmatch('<source[^>]-src="([^"]+)"') do add(src, "source") end
    for src in html:gmatch("<source[^>]-src='([^']+)'") do add(src, "source") end

    -- data-crt-options JSON blob (carries hdUrl / duration).
    local opts_raw = html:match("data%-crt%-options='(.-)'")
        or html:match('data%-crt%-options="(.-)"')
    if opts_raw then
        local opts = parse_json(html_unescape(opts_raw))
        if opts then
            if type(opts.hdUrl) == "string" then add(opts.hdUrl, "hd") end
            if type(opts.sdUrl) == "string" then add(opts.sdUrl, "sd") end
        end
    end

    -- Bare media references in inline JSON / JS.
    for u in html:gmatch('(https?://[^"\'\\)%s]+%.mp4[^"\'\\)%s]*)') do add(u, "mp4") end
    for u in html:gmatch('(https?://[^"\'\\)%s]+%.m3u8[^"\'\\)%s]*)') do add(u, "hls") end
    for u in html:gmatch('"video_url"%s*:%s*"([^"]+)"') do add(u, "json") end

    return found
end

local function scrape_meta(html)
    local m = {}
    m.og_video = html:match('<meta[^>]-property="og:video[^"]*"[^>]-content="([^"]+)"')
        or html:match('<meta[^>]-content="([^"]+)"[^>]-property="og:video[^"]*"')
    m.og_title = html:match('<meta[^>]-property="og:title"[^>]-content="([^"]+)"')
        or html:match('<meta[^>]-content="([^"]+)"[^>]-property="og:title"')
        or html:match('<meta[^>]-name="twitter:title"[^>]-content="([^"]+)"')
    m.og_image = html:match('<meta[^>]-property="og:image"[^>]-content="([^"]+)"')
        or html:match('<meta[^>]-content="([^"]+)"[^>]-property="og:image"')
    m.title = html:match("<title[^>]*>(.-)</title>")
    for k, v in pairs(m) do m[k] = html_unescape(v) end
    return m
end

local function scrape_ldjson(html)
    local urls, thumbs = {}, {}
    for block in html:gmatch('<script[^>]-type="application/ld%+json"[^>]*>(.-)</script>') do
        local decoded = unescape_json(block)
        for u in decoded:gmatch('"contentUrl"%s*:%s*"([^"]+)"') do
            urls[#urls + 1] = html_unescape(u)
        end
        for u in decoded:gmatch('"thumbnailUrl"%s*:%s*"([^"]+)"') do
            thumbs[#thumbs + 1] = html_unescape(u)
        end
    end
    return urls, thumbs
end

-- Strip "… – @blog on Tumblr" tails and "… | Tumblr" from <title> values.
local function clean_title(t)
    t = trim(t)
    if t == "" then return nil end
    t = t:gsub("%s+on Tumblr%s*$", "")
    t = t:gsub("%s*|%s*Tumblr%s*$", "")
    t = t:gsub("^Post by @[%w%-_]+%s*$", "")
    return trim_tail(t)
end

-- ─── NPF image extraction ───────────────────────────────────────────────────

-- Normalise a post id to a string for exact comparison.
--
-- Tumblr ids are 18-digit snowflakes (~8.4e17), far beyond Lua 5.2's exact
-- integer range (2^53 ~ 9.0e15). They arrive as JSON strings today, but if a
-- decoder ever hands back a number, tostring() yields "8.3512515845497e+17" --
-- lossy and unmatched. Numbers are rejected outright rather than silently
-- compared, so a future encoding change fails loudly instead of downloading
-- the wrong post.
local function id_as_string(v)
    if type(v) == "string" then return v end
    return nil
end

-- Depth-first search for THE post with the requested id.
--
-- The page ships one big <script type="application/json"> blob; the post lives
-- at PeeprRoute.initialTimeline.objects[0] today, but that path is an internal
-- route key and has changed before, so locate the object by shape instead: it
-- has a `trail` array and a post id.
--
-- The id MUST match. A timeline or recommendation bled into the same blob would
-- otherwise match by shape alone and we would queue another post's images under
-- this post's filename. Continuing the search past non-matching candidates
-- (rather than returning the first shape hit) is what makes that safe.
local function find_post_object(node, wanted_id, depth)
    if type(node) ~= "table" or depth > 12 then return nil end

    if type(node.trail) == "table" then
        local id = id_as_string(node.idString) or id_as_string(node.id)
        if id and id == wanted_id then return node end
    end

    for _, v in pairs(node) do
        if type(v) == "table" then
            local hit = find_post_object(v, wanted_id, depth + 1)
            if hit then return hit end
        end
    end
    return nil
end

-- Pull the hydration JSON out of the page and return the post with this id.
-- Returns nil when no exact match exists: guessing is worse than skipping,
-- because a wrong post yields confidently-wrong files.
local function npf_post_from_page(html, wanted_id)
    if not wanted_id then return nil end
    for blob in html:gmatch('<script[^>]-type="application/json"[^>]*>(.-)</script>') do
        local data = parse_json(blob)
        if data then
            local post = find_post_object(data, wanted_id, 0)
            if post then return post end
        end
    end
    return nil
end

-- Pick the widest variant from an NPF image block.
--
-- Ranked by pixel area, not by the size token in the URL: `s1280x1920` is a
-- bounding box, so a 854x1280 portrait and a 1280x854 landscape share it.
-- Cropped thumbnails (`cropped = true`, `_c1` buckets) are skipped outright --
-- they are square previews, not the picture.
local function best_image_variant(block)
    local media = block and block.media
    if type(media) ~= "table" then return nil end

    local best, best_area = nil, -1
    for _, v in ipairs(media) do
        if type(v) == "table" and type(v.url) == "string" and v.url ~= "" then
            local cropped = v.cropped == true or v.url:match("/s%d+x%d+_c%d+/") ~= nil
            if not cropped then
                local w = tonumber(v.width) or 0
                local h = tonumber(v.height) or 0
                local area = w * h
                if area > best_area then
                    best, best_area = v, area
                end
            end
        end
    end
    return best
end

-- The image extension to save under, derived from the variant's own type/url.
local function image_extension(variant)
    if type(variant.type) == "string" then
        local sub = variant.type:match("^image/(%w+)$")
        if sub then
            if sub == "jpeg" then return ".jpg" end
            return "." .. sub
        end
    end
    local ext = tostring(variant.url or ""):match("%.(%w+)$")
    if ext then return "." .. ext:lower() end
    return ".jpg"
end

-- Collect image blocks from a post, in author order, without duplicates.
--
-- Top-level content is checked first, then each trail entry: on reblogged posts
-- the images belong to an earlier blog and live only in the trail.
local function images_from_post(post)
    if type(post) ~= "table" then return {} end

    local out, seen = {}, {}

    local function collect(content)
        if type(content) ~= "table" then return end
        for _, block in ipairs(content) do
            if type(block) == "table" and block.type == "image" then
                local v = best_image_variant(block)
                if v and not seen[v.url] then
                    seen[v.url] = true
                    out[#out + 1] = {
                        url = html_unescape(v.url),
                        ext = image_extension(v),
                        width = tonumber(v.width) or 0,
                        height = tonumber(v.height) or 0,
                    }
                end
            end
        end
    end

    collect(post.content)

    if type(post.trail) == "table" then
        for _, entry in ipairs(post.trail) do
            if type(entry) == "table" then collect(entry.content) end
        end
    end

    return out
end

-- ─── format selection ───────────────────────────────────────────────────────

-- Prefer the highest-resolution progressive MP4, then HLS.
local function pick_best(media)
    local best_mp4, best_hls
    for _, f in ipairs(media) do
        if f.is_hls then
            if not best_hls then best_hls = f end
        else
            if not best_mp4 or f.height > best_mp4.height then best_mp4 = f end
        end
    end
    return best_mp4 or best_hls
end

-- ─── main ───────────────────────────────────────────────────────────────────

function plugin.process(url)
    local info = parse_url(url)
    if not info then
        ludo.logError("Tumblr: unsupported URL: " .. tostring(url))
        return
    end

    local blog, post_id = info.blog, info.id
    ludo.logInfo("Tumblr: resolving " .. blog .. "/" .. post_id)

    local title, thumb, author = nil, nil, nil
    local media = {}
    local page_url = url

    -- 1. Legacy blog API (may return 401 — that is fine, we fall through).
    local api_post = try_blog_api(blog, post_id)
    if api_post then
        local v = video_from_api_post(api_post)
        if v then media[#media + 1] = v end
        if type(api_post.summary) == "string" and trim(api_post.summary) ~= "" then
            title = trim(api_post.summary)
        elseif type(api_post.caption) == "string" and trim(api_post.caption) ~= "" then
            title = trim(api_post.caption):match("^[^\n]+")
        end
        thumb = api_post.thumbnail_url or thumb
        if type(api_post.trail) == "table" and type(api_post.trail[1]) == "table"
            and type(api_post.trail[1].blog) == "table" then
            author = api_post.trail[1].blog.name
        end
    else
        ludo.logInfo("Tumblr: blog API unavailable (401 / locked), using web fallbacks")
    end

    -- 2. oEmbed -> canonical permalink + embed iframe href.
    local oembed = try_oembed(url)
    local embed_url
    if oembed then
        if oembed.canonical then page_url = oembed.canonical end
        author = author or oembed.author
        embed_url = embed_url_from_oembed(oembed.html)
        local cb, cid = tostring(oembed.canonical or ""):match(
            "^https?://www%.tumblr%.com/([%w%-_]+)/(%d+)")
        if cb and cid then blog = cb end
    else
        ludo.logInfo("Tumblr: oEmbed lookup failed")
    end

    -- 3. Embed page: self-hosted <source> + external provider iframes.
    if embed_url then
        local body, status = http_get(embed_url, { ["Referer"] = "https://www.tumblr.com/" })
        if status == 200 and body then
            for _, m in ipairs(scrape_media(body)) do media[#media + 1] = m end
            local meta = scrape_meta(body)
            title = title or clean_title(meta.og_title)
            thumb = thumb or meta.og_image
        else
            ludo.logError("Tumblr: embed page returned HTTP " .. tostring(status))
        end
    end

    -- 4. Post page scrape: og:video, ld+json contentUrl, inline JSON, and the
    --    NPF image set.
    local post_obj = nil
    local page_body, page_status = http_get(page_url, { ["Referer"] = "https://www.tumblr.com/" })
    if page_status == 200 and page_body then
        post_obj = npf_post_from_page(page_body, post_id)
        for _, m in ipairs(scrape_media(page_body)) do media[#media + 1] = m end

        local meta = scrape_meta(page_body)
        local page_title = clean_title(meta.og_title)
        if not page_title or page_title:match("^Post by @") then
            page_title = clean_title(meta.title)
        end
        title = title or page_title
        thumb = thumb or meta.og_image

        local ld_urls, ld_thumbs = scrape_ldjson(page_body)
        for _, u in ipairs(ld_urls) do
            if u:match("^https?://") then
                media[#media + 1] = {
                    url = u, height = 0,
                    is_hls = u:match("%.m3u8") ~= nil, kind = "ldjson",
                }
            end
        end
        thumb = thumb or ld_thumbs[1]

        -- og:video is the full-quality self-hosted MP4 when present.
        if meta.og_video and meta.og_video:match("^https?://") then
            media[#media + 1] = {
                url = meta.og_video,
                height = 9000,                       -- wins over size-suffixed MP4s
                is_hls = meta.og_video:match("%.m3u8") ~= nil,
                kind = "og",
            }
        end
    elseif page_status ~= 200 then
        ludo.logError("Tumblr: post page returned HTTP " .. tostring(page_status))
    end

    -- Image set. Kept separate from the video candidates: a post is usually
    -- either a video or a photo set, and a mixed post should yield both.
    local images = images_from_post(post_obj)
    if #images > 0 then
        ludo.logInfo(string.format("Tumblr: found %d image(s) in post %s",
            #images, post_id))
    end

    -- Deduplicate, keeping the first (highest-priority) occurrence.
    local seen, uniq = {}, {}
    for _, m in ipairs(media) do
        if not seen[m.url] then
            seen[m.url] = true
            uniq[#uniq + 1] = m
        end
    end

    -- Filename stem shared by every file from this post.
    -- "blog-title_ID" keeps a photo set grouped and sorted in the output folder.
    local fname_title = trim(title)
    -- Tumblr pages often carry junk og:titles like "Tumblr" or "Post by @user"
    if fname_title == "" or fname_title:lower() == "tumblr"
        or fname_title:match("^Post by @") then
        fname_title = info.slug or ""
    end
    if fname_title == "" or #fname_title < 3 then
        fname_title = (author or blog or "tumblr")
    end
    fname_title = fname_title:gsub("^[Tt]umblr%s*[-–:]%s*", "")

    -- Build the stem so truncation can never drop the post id: it is the only
    -- part that guarantees uniqueness, and safe_name() cuts from the tail.
    -- Budget the blog + id first, then let the title take whatever is left,
    -- leaving room for the numeric suffix (-NN) added below.
    local tail = "-" .. post_id
    local budget = 96 - #safe_name(blog, 40) - #tail - 4
    if budget < 8 then budget = 8 end
    local stem = safe_name(blog, 40) .. "-" .. safe_name(fname_title, budget) .. tail

    -- ── image set ──────────────────────────────────────────────────────────
    -- A photo post is the normal case for this plugin's image support: queue
    -- every image, numbered so the author's order survives.
    if #images > 0 then
        local outdir = ludo.getOutputDirectory()
        local pad = #tostring(#images)
        local queued, failed = 0, 0

        for i, img in ipairs(images) do
            local fname = string.format("%s-%0" .. pad .. "d%s", stem, i, img.ext)
            local id, st, output = ludo.newDownload(
                img.url,
                outdir,
                ludo.DOWNLOAD_NOW,
                fname,
                { Referer = "https://www.tumblr.com/", Origin = "https://www.tumblr.com" })

            -- The queue id is the authority on whether a row was created:
            -- download_manager_add() returns a negative id on failure. The
            -- preflight status is only a HEAD probe result -- 0 means "no probe
            -- possible" and 403 means a CDN blocked the probe but may still
            -- serve the GET, so neither is a reliable success signal.
            if type(id) == "number" and id > 0 then
                queued = queued + 1
                local note = ""
                if st == 403 then
                    note = " (CDN blocked HEAD probe)"
                elseif st ~= 200 and st ~= 206 and st ~= 0 then
                    note = " (preflight HTTP " .. tostring(st) .. ")"
                end
                ludo.logInfo(string.format("Tumblr: image %d/%d queued%s → %s",
                    i, #images, note, tostring(output or fname)))
            else
                failed = failed + 1
                ludo.logError(string.format("Tumblr: image %d/%d not queued (id=%s, preflight=%s)",
                    i, #images, tostring(id), tostring(st)))
            end
        end

        if queued > 0 then
            ludo.logSuccess(string.format("Tumblr: queued %d/%d image(s) from post %s",
                queued, #images, post_id))
        end
        if failed > 0 and queued == 0 then
            ludo.logError("Tumblr: every image failed for post " .. post_id)
        end

        -- Images done. Only continue when the same post also carries a video.
        if #uniq == 0 then return end
    end

    -- Nothing self-hosted? Detect a reblogged external embed and say so.
    if #uniq == 0 then
        local ext = page_body and page_body:match("safe%.txmblr%.com/svc/embed/inline/([^\"'#]+)")
        if ext then
            ludo.logError("Tumblr: post only embeds external media, not a Tumblr video: "
                .. tostring(url_decode(ext)))
        else
            ludo.logError("Tumblr: no video found in post " .. post_id
                .. " (photo/text post, deleted, or private)")
        end
        return
    end

    local best = pick_best(uniq)
    if not best then
        ludo.logError("Tumblr: no playable media found in post " .. post_id)
        return
    end

    -- Video filename shares the stem built above, so a post carrying both a
    -- video and images stays grouped: "blog-title_ID.mp4" next to "-01.jpg".
    local fname = stem .. (best.is_hls and ".m3u8" or ".mp4")

    ludo.logInfo(string.format("Tumblr: selected %s%s%s",
        tostring(best.kind),
        best.height > 0 and (" @" .. tostring(best.height) .. "p") or "",
        best.is_hls and " (HLS)" or " (MP4)"))

    local _, dl_status, output = ludo.newDownload(
        best.url,
        ludo.getOutputDirectory(),
        ludo.DOWNLOAD_NOW,
        fname,
        { Referer = "https://www.tumblr.com/", Origin = "https://www.tumblr.com" })

    if dl_status == 200 or dl_status == 206 or dl_status == 0 then
        ludo.logSuccess("Tumblr: queued → " .. tostring(output or fname))
    elseif dl_status == 403 then
        ludo.logSuccess("Tumblr: queued (CDN blocked HEAD probe) → " .. tostring(output or fname))
    else
        ludo.logError("Tumblr: preflight HTTP " .. tostring(dl_status))
    end
end

return plugin
