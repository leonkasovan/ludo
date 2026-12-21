-- Windows modern controls showcase. Run with Ludo's script runner.
if not ui.LoadImageFromFile then
    ludo.logInfo("Modern controls are available on Windows")
    return
end

local icon = assert(ui.LoadImageFromFile("res/icon/ludo.ico", 24, 24))
local png = assert(ui.LoadImageFromFile("res/toolbars/32/add.png", 24, 24))
local missing, err = ui.LoadImageFromFile("res/icon/nonexistent.ico", 24, 24)
assert(missing == nil and type(err) == "string")

local win = ui.NewWindow("Modern controls - Lua demo", 600, 400, false)
win:SetMargined(1):SetBackgroundColor({0.94, 0.97, 1})
local box = ui.NewVerticalBox():SetPadded(1)
local label = ui.NewLabel("Styled Windows controls")
    :SetTextColor({0.10, 0.30, 0.58}):SetBackgroundColor({0.85, 0.92, 1})
box:Append(label, false)
local row = ui.NewHorizontalBox():SetPadded(1)
local buttons = {}
local style = { background = {0.11, 0.43, 0.84}, text = {1, 1, 1},
                border = {0.08, 0.31, 0.66}, cornerRadius = 8 }
for i, position in ipairs({"left", "right", "top", "bottom", "image-only", "text-only"}) do
    local btn = ui.NewButton(position):SetStyle(style):SetImage(i == 1 and png or icon, position)
    btn:OnClicked(function() label:SetText("Clicked: " .. position) end, nil)
    row:Append(btn, true)
    buttons[#buttons + 1] = btn
end
icon, png = nil, nil
collectgarbage("collect")
box:Append(row, false)
local progress = ui.NewProgressBar():SetStyle({track = {0.88, 0.92, 0.95},
    fill = {0.07, 0.59, 0.43}, border = {0.70, 0.76, 0.82}, cornerRadius = 8})
for _, value in ipairs({0, 1, 50, 100, -1, 65}) do
    progress:SetValue(value)
    assert(progress:Value() == value)
end
box:Append(progress, false)
local animate = ui.NewButton("Toggle progress animation")
animate:OnClicked(function() progress:SetValue(progress:Value() == -1 and 65 or -1) end, nil)
box:Append(animate, false)
local function resetStyle()
    for _, b in ipairs(buttons) do b:SetStyle(nil):SetImage(nil) end
    label:SetTextColor(nil):SetBackgroundColor(nil)
    progress:SetStyle(nil)
    win:SetBackgroundColor(nil)
end
local reset = ui.NewButton("Reset to native style")
reset:OnClicked(resetStyle, nil)
box:Append(reset, false)
win:SetChild(box)
local open = true
win:OnClosing(function() open = false; return 1 end, nil)
win:Show()
if os.getenv("LUDO_MODERN_CONTROLS_TEST") == "1" then
    assert(not pcall(function() buttons[1]:SetImage({}, "left") end))
    assert(not pcall(function() buttons[1]:SetStyle({background = {2, 0, 0}}) end))
    for _ = 1, 30 do ui.MainStep(false) end
    resetStyle()
    for _ = 1, 10 do ui.MainStep(false) end
    win:Destroy()
    ludo.logSuccess("Modern controls Lua API PASS")
    return
end
ludo.logSuccess("Modern controls Lua API PASS")
while open do
    if ui.MainStep(true) == 0 then break end
end
