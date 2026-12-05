local plugin = {
    name    = "Google Drive",
    version = "20260325",
	creator = "Dhani Novan"
}

-- Extract the Google Drive file id from any supported URL shape.
-- Mirrors yt-dlp GoogleDriveIE._VALID_URL.
local function extract_file_id(url)
	local host = (url:match("^https?://([^/]+)/") or ""):lower()
	if host == "video.google.com" then
		return url:match("[?&]docid=([%w_-]+)")
	end
	return url:match("/file/d/([%w_-]+)")
		or url:match("[?&]id=([%w_-]+)")
end

function plugin.validate(url)
	if type(url) ~= "string" then return false end
	local host = (url:match("^https?://([^/]+)/") or ""):lower()
	if host == "video.google.com" then
		return url:match("[?&]docid=([%w_-]+)") ~= nil
	end
	if host ~= "drive.google.com" and host ~= "docs.google.com"
		and host ~= "drive.usercontent.google.com" then
		return false
	end
	return extract_file_id(url) ~= nil
end

function plugin.process(url)
	-- ludo.logInfo("Processing: " .. url)
	local id, status, headers
	
	-- Step 1: Extract the file ID from the URL
	local file_id = extract_file_id(url)
	
	if file_id == nil then
		ludo.logError("Invalid response URL. Can't find google file id") 
		return nil
	end
	
	-- Step 2:
	local real_url = "https://drive.google.com/uc?export=download&id=" .. file_id
	_, status, headers = http.head(real_url)
	if status ~= 200 then
		ludo.logError("Fail to get info header") 
		return nil
	end
	
	-- Step 3:
	id, status, output = nil, nil, nil
	local ct = (headers or {})["content-type"] or (headers or {})["Content-Type"] or ""
	if ct:sub(1, 4) == "text" then -- over 100MB
		local content
		content, status, headers = http.get(real_url)
		local uuid = string.match(content, '"uuid" value="([%w_%-]+)"></form>')
		if not uuid then
			ludo.logError("Invalid response URL. Can't find uuid")
			return nil
		end
		local confirm_token = string.match(content, '"confirm" value="([%w]+)">')
		if not confirm_token then
			ludo.logError("[Error] Invalid response URL. Can't find confirm_token")
			return nil
		end
		real_url = "https://drive.usercontent.google.com/download?export=download&id=" .. file_id .. "&confirm=" .. confirm_token .. "&uuid=" .. uuid
		ludo.logInfo("File is larger than 100MB, downloading with confirm token")
		id, status, output = ludo.newDownload(real_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW)
	else -- below 100MB
		ludo.logInfo("File is smaller than 100MB, downloading directly")
		id, status, output = ludo.newDownload(real_url, ludo.getOutputDirectory(), ludo.DOWNLOAD_NOW)
	end
	if status == 200 then
        ludo.logInfo("Processing " .. output)
    else
        ludo.logError("Download failed. Status: " .. status)
    end
	return id
end

return plugin