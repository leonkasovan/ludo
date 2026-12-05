-- mediafire.lua
--
-- Ludo plugin for MediaFire.
--
-- MediaFire has no yt-dlp extractor, so this follows yt-dlp conventions
-- rather than a reference implementation:
--   * host matched by exact name, including the `app.` SPA host,
--   * every pattern anchored with `^` and using escaped dots / strict
--     character classes (no `.+` catch-alls),
--   * keys validated as MediaFire actually issues them (alphanumeric).
--
-- Two shapes are handled:
--
--   File pages
--     https://www.mediafire.com/file/<key>[/<name>[/file]]
--     The download anchor (id="downloadButton") points at
--     downloadNNN.mediafire.com, which is what actually gets queued.
--
--   Folders
--     https://app.mediafire.com/folder/<key>   (new SPA front-end)
--     https://www.mediafire.com/folder/<key>   (classic front-end)
--     The SPA serves only a browser shell, so the listing comes from
--     api/1.5/folder/get_content.php. Every file is handed to the file path
--     through ludo.addURL(), so each one gets its own CDN resolution and
--     filename instead of duplicating that logic here.
--
-- File/path are the only two MediaFire shapes: /view/ pages are just a
-- preview of a file and carry no download link.

local plugin = {
	name    = "MediaFire",
	version = "20261206",
	creator = "Dhani Novan",
}

local TIMEOUT = 30
local API = "https://www.mediafire.com/api/1.5"
local UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
	.. "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/136.0.0.0 Safari/537.36"

-- Safety stop for the folder chunk loop; MediaFire pages 100 entries at a time.
local MAX_FOLDER_CHUNKS = 50

local function safe_name(s, maxlen)
	return (tostring(s or "")):gsub("[\\/:*?\"<>|%z]", "_"):sub(1, maxlen or 80)
end

-- ─── URL parsing ────────────────────────────────────────────────────────────

-- Returns the file key and the display name from a MediaFire file URL.
-- Both are URL-encoded path segments, so they are decoded here.
local function parse_file_url(url)
	local key, name = url:match("^https?://[^/]+/file/(%w+)/([^/?#]+)")
	if not key then
		key = url:match("^https?://[^/]+/file/(%w+)")
	end
	if not key then return nil end
	if name then
		name = http.url_decode(name)
	end
	return key, name
end

-- Returns the folder key from a MediaFire folder URL. Nested folder URLs carry
-- the key as the first path segment; any trailing segments are ignored.
local function parse_folder_url(url)
	return url:match("^https?://[^/]+/folder/(%w+)")
end

-- ─── folder API ─────────────────────────────────────────────────────────────

-- Call one MediaFire 1.5 API endpoint. Returns response.response on Success.
-- Query parameters are emitted in sorted order so the request URL is stable
-- across runs (pairs() order is not defined).
local function api_call(endpoint, params)
	local keys = {}
	for k in pairs(params) do keys[#keys + 1] = k end
	table.sort(keys)

	local query = {}
	for _, k in ipairs(keys) do
		query[#query + 1] = k .. "=" .. http.url_encode(tostring(params[k]))
	end

	local url = API .. "/" .. endpoint .. "?" .. table.concat(query, "&")
	local body, status = http.get(url, {
		user_agent = UA,
		timeout = TIMEOUT,
		follow_redirects = true,
	})
	if status ~= 200 then return nil, "HTTP " .. tostring(status) end

	local ok, data = pcall(json.decode, body)
	if not ok or type(data) ~= "table" then return nil, "JSON decode failed" end

	local response = data.response
	if type(response) ~= "table" then return nil, "unexpected API payload" end
	if response.result ~= "Success" then
		return nil, "API result: " .. tostring(response.result or "unknown")
	end
	return response, nil
end

-- List every file in a folder, following the chunked pagination.
local function folder_files(folder_key)
	local files = {}
	local chunk = 1

	while true do
		local response, err = api_call("folder/get_content.php", {
			folder_key = folder_key,
			content_type = "files",
			response_format = "json",
			chunk = chunk,
		})
		if not response then return nil, err end

		local content = response.folder_content or {}
		for _, f in ipairs(content.files or {}) do
			if type(f) == "table" and type(f.quickkey) == "string" then
				files[#files + 1] = f
			end
		end

		if content.more_chunks ~= "yes" then break end
		chunk = chunk + 1
		if chunk > MAX_FOLDER_CHUNKS then
			ludo.logInfo("MediaFire: stopping after " .. MAX_FOLDER_CHUNKS .. " pages")
			break
		end
	end

	return files, nil
end

-- Count subfolders so a partially-followed tree is reported, not silent.
local function folder_subfolders(folder_key)
	local response = select(1, api_call("folder/get_content.php", {
		folder_key = folder_key,
		content_type = "folders",
		response_format = "json",
		chunk = 1,
	}))
	if not response then return 0 end
	return #(response.folder_content and response.folder_content.folders or {})
end

-- ─── validate ───────────────────────────────────────────────────────────────

function plugin.validate(url)
	if type(url) ~= "string" then return false end

	local host = (url:match("^https?://([^/]+)/") or ""):lower()
	if host ~= "mediafire.com" and host ~= "www.mediafire.com"
		and host ~= "app.mediafire.com" then
		return false
	end

	return parse_file_url(url) ~= nil or parse_folder_url(url) ~= nil
end

-- ─── file ───────────────────────────────────────────────────────────────────

local function process_file(url)
	local key, name = parse_file_url(url)
	if not key then
		ludo.logError("MediaFire: could not parse the file key from " .. url)
		return
	end

	ludo.logInfo("MediaFire: resolving file " .. key)

	local body, status, headers = http.get(url, {
		user_agent = UA,
		timeout = TIMEOUT,
		follow_redirects = true,
	})

	-- A direct hit on the file itself (MediaFire sometimes redirects straight
	-- to the CDN) means there is no page to scrape; queue what we got.
	local ct = ""
	if type(headers) == "table" then
		ct = (headers["Content-Type"] or headers["content-type"] or ""):lower()
	end
	if status == 200 and ct ~= "" and not ct:find("text", 1, true) then
		ludo.logInfo("MediaFire: URL already serves the file (" .. ct .. ")")
		local fname = safe_name(name or key)
		local id, dl_status, output = ludo.newDownload(
			url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
			{ Referer = "https://www.mediafire.com/" })
		if dl_status == 200 or dl_status == 206 or dl_status == 0 then
			ludo.logSuccess("MediaFire: queued → " .. tostring(output or fname))
		else
			ludo.logError("MediaFire: preflight HTTP " .. tostring(dl_status))
		end
		return id
	end

	if status ~= 200 then
		ludo.logError("MediaFire: page HTTP " .. tostring(status))
		return
	end

	-- The download anchor carries id="downloadButton"; fall back to any
	-- downloadNNN.mediafire.com link when the id is absent.
	local real_url = body:match('id="downloadButton"[^>]-href="(https://download[%w%-%.]+/[^"]+)"')
		or body:match('href="(https://download%d+%.mediafire%.com/[^"]+)"')

	if not real_url then
		ludo.logError("MediaFire: could not extract the direct download URL")
		local debug_file = ludo.getOutputDirectory() .. "/mediafire_debug.html"
		local file = io.open(debug_file, "w")
		if file then
			file:write(body)
			file:close()
			ludo.logInfo("MediaFire: page saved for inspection: " .. debug_file)
		end
		return
	end

	real_url = real_url:gsub("&amp;", "&")

	-- Prefer the name from the URL; fall back to the one on the CDN link.
	local fname = safe_name(name or real_url:match("/([^/]+)$"))
	if not fname:find("%.") then
		fname = fname .. ".bin"
	end

	local id, dl_status, output = ludo.newDownload(
		real_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW, fname,
		{ Referer = url })

	if dl_status == 200 or dl_status == 206 or dl_status == 0 then
		ludo.logSuccess("MediaFire: queued → " .. tostring(output or fname))
	elseif dl_status == 403 then
		ludo.logSuccess("MediaFire: queued (HEAD blocked) → " .. tostring(output or fname))
	else
		ludo.logError("MediaFire: preflight HTTP " .. tostring(dl_status))
	end
	return id
end

-- ─── folder ─────────────────────────────────────────────────────────────────

local function process_folder(url)
	local folder_key = parse_folder_url(url)
	if not folder_key then
		ludo.logError("MediaFire: could not parse the folder key from " .. url)
		return
	end

	ludo.logInfo("MediaFire: listing folder " .. folder_key)

	local files, err = folder_files(folder_key)
	if not files then
		ludo.logError("MediaFire: folder listing failed: " .. tostring(err))
		return
	end

	local subfolders = folder_subfolders(folder_key)
	if subfolders > 0 then
		ludo.logInfo("MediaFire: " .. subfolders
			.. " subfolder(s) present; only files in this folder are queued")
	end

	if #files == 0 then
		ludo.logError("MediaFire: folder " .. folder_key .. " contains no files")
		return
	end

	ludo.logInfo("MediaFire: " .. #files .. " file(s) found, queueing each...")

	local queued, seen = 0, {}
	for _, f in ipairs(files) do
		local quickkey = f.quickkey
		if not seen[quickkey] then
			seen[quickkey] = true

			-- Build the canonical file URL from the quickkey and the real file
			-- name. MediaFire advertises normal_download with double-encoded
			-- names; constructing it here keeps the name single-encoded so the
			-- file path can decode it straight into a filename.
			local target = "https://www.mediafire.com/file/" .. quickkey
			if type(f.filename) == "string" and f.filename ~= "" then
				target = target .. "/" .. http.url_encode(f.filename) .. "/file"
			end

			if ludo.addURL and ludo.addURL(target) then
				queued = queued + 1
			else
				ludo.logError("MediaFire: could not queue " .. tostring(f.filename or quickkey))
			end
		end
	end

	if queued > 0 then
		ludo.logSuccess("MediaFire: queued " .. queued .. "/" .. #files
			.. " file(s) from folder " .. folder_key)
	else
		ludo.logError("MediaFire: no files could be queued from folder " .. folder_key)
	end
end

-- ─── entry point ────────────────────────────────────────────────────────────

function plugin.process(url)
	if parse_folder_url(url) then
		return process_folder(url)
	end
	return process_file(url)
end

return plugin
