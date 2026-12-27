-- The client takes its own name, class, race and side from the character it logged in with, and keeps them. The viewer
-- can show another character without a login. What the stock interface then still says of the first one is put right
-- here, with what the server told of the one on screen.

local HORDE = { Orc = true, Scourge = true, Tauren = true, Troll = true, BloodElf = true }

local shown  -- The GUID the interface stands for now.

local function own()
    local guid = UnitGUID("player")
    if not guid then return end
    local _, class, _, race, _, name = GetPlayerInfoByGUID(guid)
    if name and name ~= "" then return guid, name, class, race end
end

local function writeName()
    local _, name = own()
    -- In a vehicle the frame is the vehicle's, and its name is right.
    if name and PlayerFrame.unit == "player" then PlayerName:SetText(name) end
end

local function writeSide()
    local _, _, _, race = own()
    if race and PlayerPVPIcon:IsShown() and not UnitIsPVPFreeForAll("player") then
        PlayerPVPIcon:SetTexture("Interface\\TargetingFrame\\UI-PVP-" .. (HORDE[race] and "Horde" or "Alliance"))
    end
end

-- The stock frame looks its group up by the first one's name, and may find that one in the same raid.
local function writeGroup()
    local _, name = own()
    if not name then return end
    PlayerFrameGroupIndicator:Hide()
    for i = 1, GetNumRaidMembers() do
        local member, _, group = GetRaidRosterInfo(i)
        if member == name then
            PlayerFrameGroupIndicatorText:SetText(GROUP .. " " .. group)
            PlayerFrameGroupIndicator:SetWidth(PlayerFrameGroupIndicatorText:GetWidth() + 40)
            PlayerFrameGroupIndicator:Show()
        end
    end
end

local function meter(guid, name)
    if not (Recount and Recount.ResetData and Recount.db2) then return end
    Recount.PlayerName, Recount.PlayerGUID = name, guid
    Recount:ResetData()
end

-- The meter calls the owner of the player's pet by the first one's name.
if Recount and Recount.FindOwnerPetFromGUID then
    local find = Recount.FindOwnerPetFromGUID
    function Recount:FindOwnerPetFromGUID(...)
        local owner, ownerGUID = find(self, ...)
        if ownerGUID and ownerGUID == UnitGUID("player") then
            local _, name = own()
            owner = name or owner
        end
        return owner, ownerGUID
    end
end

-- The totems under the player's frame give way to a pet, but not a shaman's. Which class it is, they ask of the client.
if TotemFrame_Update then
    setfenv(TotemFrame_Update, setmetatable({
        UnitClass = function(unit)
            if unit == "player" then
                local _, _, class = own()
                if class then return class, class end
            end
            return UnitClass(unit)
        end,
    }, { __index = _G, __newindex = _G }))
end

local function settle(guid, name)
    if shown and shown ~= guid then
        for i = 1, NUM_CHAT_WINDOWS do _G["ChatFrame" .. i]:Clear() end
        GameTooltip:Hide()
        PlayerPortrait:SetTexture(nil)  -- Else the last one's face stays until the new one is loaded.
    end
    -- After a login too: what was saved under this name may be another's.
    if shown ~= guid then meter(guid, name) end
    shown = guid
    writeName()
    writeSide()
    writeGroup()
end

-- The viewer hears add-on messages. So whoever records knows from the client itself whom it shows.
local telling = CreateFrame("Frame")
telling:Hide()
telling:SetScript("OnUpdate", function(self)
    local guid, name = own()
    if not name then return end  -- The answer with the name is still on its way.
    if shown ~= guid then settle(guid, name) end
    if PlayerName:GetText() ~= name then return end
    self:Hide()
    SendAddonMessage("wb-shows", name, "WHISPER", name)
end)

-- The stock raid groups come and go some frames after the group does, and in combat not at all. The viewer holds combat
-- back until they stand as they should, so it has to know how they stand: 1 on screen, 0 not, - none are to come,
-- because no places for them are saved.
local frames
local function placed()
    local camera = WarcraftBuddyRecorderCamera
    local places = RAID_PULLOUT_POSITIONS
    return camera and camera.raidGroups or type(places) == "table" and next(places)
end
local watching = CreateFrame("Frame")
watching:SetScript("OnUpdate", function()
    local out = placed() and "0" or "-"
    for i = 1, NUM_RAID_PULLOUT_FRAMES or 0 do
        if _G["RaidPullout" .. i]:IsShown() then out = "1" end
    end
    local now = GetNumRaidMembers() .. " " .. out
    if now ~= frames then
        frames = now
        SendAddonMessage("wb-frames", now, "WHISPER", UnitName("player"))
    end
end)

local f = CreateFrame("Frame")
f:RegisterEvent("PLAYER_ENTERING_WORLD")
f:RegisterEvent("UNIT_NAME_UPDATE")
f:SetScript("OnEvent", function(_, event, unit)
    if event == "UNIT_NAME_UPDATE" and unit ~= "player" then return end
    if event == "PLAYER_ENTERING_WORLD" then
        telling:Show()
        frames = nil
    end
    local guid, name = own()
    if guid then settle(guid, name) end
end)
hooksecurefunc("UnitFrame_Update", function(frame) if frame == PlayerFrame then writeName() end end)
hooksecurefunc("PlayerFrame_UpdatePvPStatus", writeSide)
hooksecurefunc("PlayerFrame_UpdateGroupIndicator", writeGroup)

-- On every entry but the first the stock bars slide in from below. In combat that is refused half way, and they stay
-- off the screen. They are where they belong already.
for _, bar in ipairs({ MainMenuBar, MainMenuBarArtFrame }) do bar:UnregisterEvent("PLAYER_ENTERING_WORLD") end
