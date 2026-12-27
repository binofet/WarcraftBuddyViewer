-- The two add-ons against a stock interface of a few lines. lua5.1 tests/addon_test.lua
local frames, sent, hidden, me, class, raid, status, ghost = {}, {}, {}, "A", "WARRIOR", 0, nil, false
local people = { A = { "Anna", "WARRIOR", "Orc" }, B = { "Bert", "SHAMAN", "Tauren" } }

local function frame()
    local f = { events = {}, scripts = {}, shown = true }
    function f:RegisterEvent(e) self.events[e] = true end
    function f:UnregisterEvent(e) self.events[e] = nil end
    function f:SetScript(what, run) self.scripts[what] = run end
    function f:Show() self.shown = true end
    function f:Hide() self.shown = false end
    function f:IsShown() return self.shown end
    function f:SetText(text) self.text = text end
    function f:GetText() return self.text end
    function f:GetWidth() return 0 end
    function f:Clear() end
    f.SetTexture, f.SetWidth = f.Clear, f.Clear
    frames[#frames + 1] = f
    return f
end
function CreateFrame() return frame() end
local function fire(event, ...)
    for _, f in ipairs(frames) do if f.events[event] then f.scripts.OnEvent(f, event, ...) end end
end
local function turn()
    for _, f in ipairs(frames) do if f.shown and f.scripts.OnUpdate then f.scripts.OnUpdate(f, 0) end end
end

for _, name in ipairs({ "PlayerFrame", "PlayerName", "PlayerPVPIcon", "PlayerPortrait", "PlayerFrameGroupIndicator",
    "PlayerFrameGroupIndicatorText", "GameTooltip", "MainMenuBar", "MainMenuBarArtFrame", "ReadyCheckFrame",
    "RaidPullout1", "ChatFrame1", "StaticPopup1", "StaticPopup2", "GroupLootFrame1" }) do _G[name] = frame() end
PlayerFrame.unit = "player"
NUM_CHAT_WINDOWS, NUM_RAID_PULLOUT_FRAMES, STATICPOPUP_NUMDIALOGS, NUM_GROUP_LOOT_FRAMES, GROUP = 1, 1, 2, 1, "Group"
DUEL_COUNTDOWN = "Duel starting: %d"
function UnitGUID() return me end
function UnitName() return "Anna" end  -- The client's own memory: always the first one.
function UnitClass() return "Warrior", "WARRIOR" end
function GetPlayerInfoByGUID(guid) local p = people[guid]; return p[2], p[2], p[3], p[3], 2, p[1], "" end
function UnitIsPVPFreeForAll() return false end
function UnitIsDeadOrGhost() return ghost end
function GetReadyCheckStatus() return status end
function GetNumRaidMembers() return raid end
function GetRaidRosterInfo(i) return i == 2 and "Bert" or "Else", 0, 3 end
function SendAddonMessage(what, text) sent[#sent + 1] = what .. " " .. text end
function StaticPopup_Hide(which) hidden[which] = true end
function hooksecurefunc() end
function TotemFrame_Update() local _, c = UnitClass("player"); class = c; total = 1 end
Recount = { db2 = {}, ResetData = function() end,
    FindOwnerPetFromGUID = function(_, pet) if pet == "pet" then return UnitName("player"), me end return "Else", "E" end }

dofile("client/WarcraftBuddySwitch/Switch.lua")
dofile("client/WarcraftBuddyAnswers/Answers.lua")

fire("PLAYER_ENTERING_WORLD"); turn(); TotemFrame_Update()
assert(table.concat(sent, "|") == "wb-shows Anna|wb-frames 0 1", table.concat(sent, "|"))
assert(class == "WARRIOR" and Recount:FindOwnerPetFromGUID("pet") == "Anna")

-- Another one, without a login, in a client that has no places for raid groups.
fire("PLAYER_LEAVING_WORLD")
assert(not StaticPopup1.shown and not StaticPopup2.shown and not GroupLootFrame1.shown and not ReadyCheckFrame.shown)
me, raid, sent, RaidPullout1.shown = "B", 15, {}, false
fire("PLAYER_ENTERING_WORLD"); turn(); TotemFrame_Update()
assert(table.concat(sent, "|") == "wb-shows Bert|wb-frames 15 -", table.concat(sent, "|"))
assert(class == "SHAMAN" and total == 1 and PlayerName.text == "Bert")
assert(Recount:FindOwnerPetFromGUID("pet") == "Bert" and Recount:FindOwnerPetFromGUID("x") == "Else")

-- With places: not yet, then there.
sent, WarcraftBuddyRecorderCamera = {}, { raidGroups = {} }
turn(); RaidPullout1.shown = true; turn(); turn()
assert(table.concat(sent, "|") == "wb-frames 15 0|wb-frames 15 1", table.concat(sent, "|"))

-- Raised: as a ghost he may still be asked, alive not.
ghost = true; fire("PLAYER_ALIVE"); assert(not hidden.RESURRECT)
ghost = false; fire("PLAYER_UNGHOST"); assert(hidden.RESURRECT and hidden.RESURRECT_NO_TIMER)
fire("CHAT_MSG_SYSTEM", "Bert has come online."); assert(not hidden.DUEL_REQUESTED)
fire("CHAT_MSG_SYSTEM", "Duel starting: 3"); assert(hidden.DUEL_REQUESTED)
ReadyCheckFrame.shown, status = true, "waiting"
fire("READY_CHECK_CONFIRM", "raid2", 1); assert(ReadyCheckFrame.shown)
status = "ready"; fire("READY_CHECK_CONFIRM", "player", 1); assert(not ReadyCheckFrame.shown)
print("all good")
