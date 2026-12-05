local plugin = {
	name	= "Dropbox",
	version = "20260329",
	creator = "Dhani Novan"
}

function plugin.validate(url)
	if type(url) ~= "string" then return false end
	local host = (url:match("^https?://([^/]+)/") or ""):lower()
	if host ~= "dropbox.com" and host ~= "www.dropbox.com" then return false end
	-- Mirrors yt-dlp DropboxIE._VALID_URL:
	--   /scl/fi/ID, /scl/fo/ID, /e/scl/fi/ID, /s/ID, /sh/ID
	return url:match("^https?://[^/]+/scl/f[io]/%w+") ~= nil
		or url:match("^https?://[^/]+/e/scl/f[io]/%w+") ~= nil
		or url:match("^https?://[^/]+/s%w?/%w+") ~= nil
end

function plugin.process(url)
	-- Request the direct file: replace dl=0, or append dl=1 when absent.
	if url:find("[?&]dl=") then
		url = url:gsub("dl=0", "dl=1")
	else
		url = url .. (url:find("?", 1, true) and "&" or "?") .. "dl=1"
	end
	local id, status, output = ludo.newDownload(url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW)
	if status == 200 then
        ludo.logInfo("Processing " .. output)
    else
        ludo.logError("Download failed. Status: " .. status)
    end
	return id
end

return plugin