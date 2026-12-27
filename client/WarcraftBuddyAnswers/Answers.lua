-- Whoever is watched answers elsewhere, and nobody clicks here. The stock interface closes a question at the click, so
-- it would stay until its time is up. Here it goes as soon as the answer shows. An invitation to a group and a summons
-- are closed by the viewer: for those the client has a packet.

local RAISE = { "RESURRECT", "RESURRECT_NO_SICKNESS", "RESURRECT_NO_TIMER" }

-- "Duel starting: 3", in the client's own language.
local countdown = DUEL_COUNTDOWN and "^" .. DUEL_COUNTDOWN:gsub("[%^%$%(%)%.%[%]%*%+%-%?]", "%%%0"):gsub("%%d", "%%d+")

local on = {}

-- Also fired when a dead one becomes a ghost, who may still be asked.
function on.PLAYER_ALIVE()
    if UnitIsDeadOrGhost("player") then return end
    for _, which in ipairs(RAISE) do StaticPopup_Hide(which) end
end
on.PLAYER_UNGHOST = on.PLAYER_ALIVE

function on.CHAT_MSG_SYSTEM(text)
    if countdown and text and text:find(countdown) then StaticPopup_Hide("DUEL_REQUESTED") end
end

function on.READY_CHECK_CONFIRM()
    local status = GetReadyCheckStatus("player")
    if status == "ready" or status == "notready" then ReadyCheckFrame:Hide() end
end

-- What one was asked is nothing to the next one, or to the same one elsewhere.
function on.PLAYER_LEAVING_WORLD()
    for i = 1, STATICPOPUP_NUMDIALOGS do _G["StaticPopup" .. i]:Hide() end
    for i = 1, NUM_GROUP_LOOT_FRAMES do _G["GroupLootFrame" .. i]:Hide() end
    ReadyCheckFrame:Hide()
end

local f = CreateFrame("Frame")
for event in pairs(on) do f:RegisterEvent(event) end
f:SetScript("OnEvent", function(_, event, ...) on[event](...) end)
