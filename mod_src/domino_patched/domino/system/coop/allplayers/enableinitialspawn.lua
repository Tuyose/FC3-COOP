-- [FC3SeamlessCoop] Auto-patched by domino_patcher.py (base_game_ammo_progression, boot_jas020_via_cmissionmanager)
EnableInitialSpawn = {
}

function EnableInitialSpawn:Create(cbox)
end

function EnableInitialSpawn:Init(cbox)
	math.random();
	self.dominoGadget = nil;
	self.isRaining = 0;
	self.transitionFactor = 1;
	self.rainTimer = 0;
	self.transitionLoops = 0;
	self.totalPlayerCount = 0;
	self.deadPlayerCount = 0;
	self.callidPlayersSpawned = nil;
end

function EnableInitialSpawn:ShutDown()
	self:StopListeningEvents();
end

function EnableInitialSpawn:ResetTransitionToClearTimer()
	if(self.transitionTimer == nil) then
		self.transitionTimer = CDominoDelayManager_GetInstance():CreateDelay(10, self, "TransitionToClearWeatherLoop");
		if (self.transitionTimer ~= nil) then
			CDominoDelayManager_GetInstance():SendCommand(self.transitionTimer, "start");
		else
			System:Warning("Can't create a timer!");
		end
	else
		CDominoDelayManager_GetInstance():SendCommand(self.transitionTimer, "restart");
	end
end

function EnableInitialSpawn:TransitionToClearWeatherLoop()
	self.transitionLoops = self.transitionLoops + 1;
	self.transitionFactor = self.transitionFactor - 0.1;

	self.dominoGadget = CAPI_Pawn.SpawnWeapon(GetLocalPlayerId(), "gadgets:FC3/TransitionToStorm_"..tostring(self.transitionFactor):sub(1, 3));
	if (self.dominoGadget ~= nil) then
		CAPI_Player.AddGadget(GetLocalPlayerId(), self.dominoGadget);
		self.dominoGadget = nil;
	end

	if (self.transitionLoops == 10) then
		self.dominoGadget = CAPI_Pawn.SpawnWeapon(GetLocalPlayerId(), "gadgets:FC3/TransitionToClear");
		if (self.dominoGadget ~= nil) then
			CAPI_Player.AddGadget(GetLocalPlayerId(), self.dominoGadget);
			self.dominoGadget = nil;
		end
		self.transitionLoops = 0;
		self.isRaining = 0;
		self.transitionFactor = 1;
	else
		self:ResetTransitionToClearTimer();
	end
end

function EnableInitialSpawn:ShowPostFXAllPlayers(postFxStr)
	for playerSlot = 0, 10 do
		player = GetPlayerInSlot(playerSlot)
		CAPI_Player.StartPostFX(player, postFxStr);
	end
end

function EnableInitialSpawn:ResetTimeOfDayLoopTimer()
	if(self.todTimer == nil) then
		self.todTimer = CDominoDelayManager_GetInstance():CreateDelay(0.1, self, "TimeOfDayLoop")
	if (self.todTimer ~= nil) then
		CDominoDelayManager_GetInstance():SendCommand(self.todTimer, "start")
	else
		System:Warning("Can't create a timer!")
	end
	else
		CDominoDelayManager_GetInstance():SendCommand(self.todTimer, "restart")
	end
end

function EnableInitialSpawn:ResetLoopTimer()
	if(self.Timer == nil) then
		self.Timer = CDominoDelayManager_GetInstance():CreateDelay(1, self, "MainLoop")
	if (self.Timer ~= nil) then
		CDominoDelayManager_GetInstance():SendCommand(self.Timer, "start")
	else
		System:Warning("Can't create a timer!")
	end
	else
		CDominoDelayManager_GetInstance():SendCommand(self.Timer, "restart")
	end
end

function EnableInitialSpawn:GetPlayerCount()
	local playerCount = 0
	for playerSlot = 0, 10 do
		player = GetPlayerInSlot(playerSlot)
		if (player ~= GetInvalidEntityId() and CAPI_Entity.IsEntityLoaded(player)) then
			playerCount = playerCount + 1
		end
	end
	return playerCount
end

function EnableInitialSpawn:GetDeadPlayerCount()
	local deadPlayerCount = 0
	for playerSlot = 0, 10 do
		player = GetPlayerInSlot(playerSlot)
		if (CAPI_Pawn.IsPawnDead(player)) then
			deadPlayerCount = deadPlayerCount + 1
		end
	end
	return deadPlayerCount
end

function EnableInitialSpawn:TimeOfDayLoop()
	local currentHour, currentMinute, currentSecond = unpack(GetTimeOfDay())
	SetTimeOfDay(currentHour, currentMinute, currentSecond)
	self:ResetTimeOfDayLoopTimer()
end

function EnableInitialSpawn:MainLoop()

	EnableUnlimitedAmmo(0) -- [FC3SeamlessCoop] base-game ammo

	-- Wake up vehicle physics automatically
	for _,e in ipairs(GetEntitiesStartsWith("CoopVehicle_")) do
		CAPI_Entity.StartPhysOnEntity(e)
	end

	self.totalPlayerCount = self:GetPlayerCount()
	if (self.totalPlayerCount >= 1 and self._fc3CampaignStarted ~= true) then
		self:StartOriginalCampaignOnce()
	end
	self.deadPlayerCount = self:GetDeadPlayerCount()

	-- Respawn players only when revive timer expires
	if (self.deadPlayerCount > 0) then
		for playerSlot = 0, 10 do
			player = GetPlayerInSlot(playerSlot)
			if (CoopDoGetPawnState(playerSlot) == 1 and self.deadPlayerCount ~= self.totalPlayerCount) then
				SetCoopCheckPoint()
			end
		end
	end

	-- Dynamic weather script
	self.rainTimer = self.rainTimer + 1;
	if (self.rainTimer >= 240) then
		self.rainTimer = 0;

		if (self.isRaining == 1 and self.transitionLoops == 0) then
			self:TransitionToClearWeatherLoop();
		end

		if (self.isRaining == 0) then
			if (math.random(1, 15) == 5) then
				self.dominoGadget = CAPI_Pawn.SpawnWeapon(GetLocalPlayerId(), "gadgets:FC3/TransitionToStorm");
				if (self.dominoGadget ~= nil) then
					CAPI_Player.AddGadget(GetLocalPlayerId(), self.dominoGadget);
					self.dominoGadget = nil;
				end
				self.isRaining = 1;
			end
		end

	end

	self:ResetLoopTimer()
end

function EnableInitialSpawn:In()
	if ((self.callidPlayersSpawned == nil) and (self.PlayersSpawned ~= DummyFunction)) then
		self.callidPlayersSpawned = CScriptCallbackSystem_GetInstance():RegisterGenericCallback(self, "OnPlayersSpawned", "AllPlayersSpawned")
	end

	CoopEnableInitialSpawn()

	-- Set clear weather on spawn
	self.dominoGadget = CAPI_Pawn.SpawnWeapon(GetLocalPlayerId(), "gadgets:FC3/TransitionToClear");
	if (self.dominoGadget ~= nil) then
		CAPI_Player.AddGadget(GetLocalPlayerId(), self.dominoGadget);
		self.dominoGadget = nil;
	end

	-- Initialize time of day script loop
	self:TimeOfDayLoop()

	-- Initialize main script loop
	self:MainLoop()

	return self:Out()
end

function EnableInitialSpawn:StopListeningEvents()
	if(self.callidPlayersSpawned ~= nil) then
		CScriptCallbackSystem_GetInstance():RemoveGenericCallback("AllPlayersSpawned", self.callidPlayersSpawned)
		self.callidPlayersSpawned = nil
	end
end

function EnableInitialSpawn:OnPlayersSpawned()
	self:StopListeningEvents()
	return self:PlayersSpawned()
end


local FC3_CAMPAIGN_CHAIN = {
	{ name = "CH01_JAS_020", script = "Domino/user/fc3/FC3_MainMissions/JAS_020/JAS_020_MAIN.JAS_020_MAIN.lua", spawn = "2074483800657629244", firstBlockId = "138243681322778", firstBlockScript = "Domino/user/fc3/FC3_MainMissions/JAS_020/JAS_020_B05C/JAS_020_B05C.JAS_020_B05C.lua" },
	{ name = "CH02_JAS_060", script = "Domino/user/fc3/FC3_MainMissions/JAS_060/JAS_060_MAIN.JAS_060_MAIN.lua", spawn = "2074523898549912232" },
	{ name = "CH02_DOC_020", script = "Domino/user/fc3/FC3_MainMissions/DOC_020/DOC_020_MAIN.DOC_020_MAIN.lua", spawn = "" },
	{ name = "CH02_JAS_080", script = "Domino/user/fc3/FC3_MainMissions/JAS_080/JAS_080_MAIN.JAS_080_MAIN.lua", spawn = "" },
	{ name = "CH02_JAS_100", script = "Domino/user/fc3/FC3_MainMissions/JAS_100/JAS_100_MAIN.JAS_100_MAIN.lua", spawn = "" },
	{ name = "CH03_DEN_020", script = "Domino/user/fc3/FC3_MainMissions/DEN_020/DEN_020_MAIN.DEN_020_MAIN.lua", spawn = "" },
	{ name = "CH03_JAS_110", script = "Domino/user/fc3/FC3_MainMissions/JAS_110/JAS_110_MAIN.JAS_110_MAIN.lua", spawn = "" },
	{ name = "CH03_DEN_040", script = "Domino/user/fc3/FC3_MainMissions/DEN_040/DEN_040_MAIN.DEN_040_MAIN.lua", spawn = "" },
	{ name = "CH03_JAS_130", script = "Domino/user/fc3/FC3_MainMissions/JAS_130/JAS_130_MAIN.JAS_130_MAIN.lua", spawn = "2073760458575211954" },
	{ name = "CH04_CIT_010", script = "Domino/user/fc3/FC3_MainMissions/CIT_010/CIT_010_MAIN.CIT_010_MAIN.lua", spawn = "" },
	{ name = "CH04_DOC_030", script = "Domino/user/fc3/FC3_MainMissions/DOC_030/DOC_030_MAIN.DOC_030_MAIN.lua", spawn = "2077949183133758799" },
	{ name = "CH05_WIL_020", script = "Domino/user/fc3/FC3_MainMissions/WIL_020/WIL_020_MAIN.WIL_020_MAIN.lua", spawn = "" },
	{ name = "CH05_JAS_140", script = "Domino/user/fc3/FC3_MainMissions/JAS_140/JAS_140_MAIN.JAS_140_MAIN.lua", spawn = "" },
	{ name = "CH05_WIL_040", script = "Domino/user/fc3/FC3_MainMissions/WIL_040/WIL_040_MAIN.WIL_040_MAIN.lua", spawn = "" },
	{ name = "CH05_WIL_050", script = "Domino/user/fc3/FC3_MainMissions/WIL_050/WIL_050_MAIN.WIL_050_MAIN.lua", spawn = "" },
	{ name = "CH06_BAM_020", script = "Domino/user/fc3/FC3_MainMissions/BAM_020/BAM_020_MAIN.BAM_020_MAIN.lua", spawn = "" },
	{ name = "CH06_BAM_030", script = "Domino/user/fc3/FC3_MainMissions/BAM_030/BAM_030_MAIN.BAM_030_MAIN.lua", spawn = "" },
	{ name = "CH06_BAM_040", script = "Domino/user/fc3/FC3_MainMissions/BAM_040/BAM_040_MAIN.BAM_040_MAIN.lua", spawn = "" },
	{ name = "CH06_BAM_055", script = "Domino/user/fc3/FC3_MainMissions/BAM_055/BAM_055_MAIN.BAM_055_MAIN.lua", spawn = "" },
	{ name = "CH06_BAM_060", script = "Domino/user/fc3/FC3_MainMissions/BAM_060/BAM_060_MAIN.BAM_060_MAIN.lua", spawn = "" },
	{ name = "CH07_JAS_150", script = "Domino/user/fc3/FC3_MainMissions/JAS_150/JAS_150_MAIN.JAS_150_MAIN.lua", spawn = "2074646353501232403" },
	{ name = "CH07_JAS_160", script = "Domino/user/fc3/FC3_MainMissions/JAS_160/JAS_160_MAIN.JAS_160_MAIN.lua", spawn = "2074732278990248690" },
	{ name = "CH07_CIT_020", script = "Domino/user/fc3/FC3_MainMissions/CIT_020/CIT_020_MAIN.CIT_020_MAIN.lua", spawn = "" },
	{ name = "CH07_CIT_030", script = "Domino/user/fc3/FC3_MainMissions/CIT_030/CIT_030_MAIN.CIT_030_MAIN.lua", spawn = "" },
	{ name = "CH07_CIT_050", script = "Domino/user/fc3/FC3_MainMissions/CIT_050/CIT_050_MAIN.CIT_050_MAIN.lua", spawn = "2076679687949530071" },
	{ name = "CH07_WIL_060", script = "Domino/user/fc3/FC3_MainMissions/WIL_060/WIL_060_MAIN.WIL_060_MAIN.lua", spawn = "2078544024410588231" },
	{ name = "CH08_JAS_170", script = "Domino/user/fc3/FC3_MainMissions/JAS_170/JAS_170_MAIN.JAS_170_MAIN.lua", spawn = "2072407579090229546" },
	{ name = "CH08_HOY_010", script = "Domino/user/fc3/FC3_MainMissions/HOY_010/HOY_010_MAIN.HOY_010_MAIN.lua", spawn = "" },
	{ name = "CH08_HOY_020", script = "Domino/user/fc3/FC3_MainMissions/HOY_020/HOY_020_MAIN.HOY_020_MAIN.lua", spawn = "" },
	{ name = "CH08_JAS_190", script = "Domino/user/fc3/FC3_MainMissions/JAS_190/JAS_190_MAIN.JAS_190_MAIN.lua", spawn = "2073663011622495937" },
	{ name = "CH08_JAS_200", script = "Domino/user/fc3/FC3_MainMissions/JAS_200/JAS_200_MAIN.JAS_200_MAIN.lua", spawn = "" },
	{ name = "CH08_JAS_210", script = "Domino/user/fc3/FC3_MainMissions/JAS_210/JAS_210_MAIN.JAS_210_MAIN.lua", spawn = "" },
	{ name = "CH09_SAM_015", script = "Domino/user/fc3/FC3_MainMissions/SAM_015/SAM_015_MAIN.SAM_015_MAIN.lua", spawn = "" },
	{ name = "CH09_SAM_020", script = "Domino/user/fc3/FC3_MainMissions/SAM_020/SAM_020_MAIN.SAM_020_MAIN.lua", spawn = "" },
	{ name = "CH09_JAS_220", script = "Domino/user/fc3/FC3_MainMissions/JAS_220/JAS_220_MAIN.JAS_220_MAIN.lua", spawn = "" },
	{ name = "CH09_HOY_040", script = "Domino/user/fc3/FC3_MainMissions/HOY_040/HOY_040_MAIN.HOY_040_MAIN.lua", spawn = "" },
	{ name = "CH10_JAS_230", script = "Domino/user/fc3/FC3_MainMissions/JAS_230/JAS_230_MAIN.JAS_230_MAIN.lua", spawn = "2074730439441920422" },
	{ name = "CH10_JAS_240", script = "Domino/user/fc3/FC3_MainMissions/JAS_240/JAS_240_MAIN.JAS_240_MAIN.lua", spawn = "2074631723624174143" },
}

function EnableInitialSpawn:CampaignLog(msg, truncate)
	pcall(function()
		local mode = (truncate == true and "w") or "a"
		local f = io.open("fc3_coop_lua.log", mode)
		if (f ~= nil) then
			f:write(tostring(msg) .. "\n")
			f:close()
		end
	end)
end

function EnableInitialSpawn:LoadCampaignIndex()
	local idx = 1
	pcall(function()
		local f = io.open("fc3_coop_campaign_state.txt", "r")
		if (f ~= nil) then
			local raw = f:read("*all")
			f:close()
			local n = tonumber(raw)
			if (n ~= nil and n >= 1 and n <= #FC3_CAMPAIGN_CHAIN) then
				idx = math.floor(n)
			end
		end
	end)
	return idx
end

function EnableInitialSpawn:SaveCampaignIndex(idx)
	pcall(function()
		local f = io.open("fc3_coop_campaign_state.txt", "w")
		if (f ~= nil) then
			f:write(tostring(idx) .. "\n")
			f:close()
		end
	end)
end

function EnableInitialSpawn:StartOriginalCampaignOnce()
	if (self._fc3CampaignStarted == true) then return end
	self._fc3CampaignStarted = true
	self._fc3MissionIdx = self:LoadCampaignIndex()
	self._fc3ActivatingIdx = nil
	local entry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
	self:CampaignLog("=== FC3SeamlessCoop Campaign Boot ===", true)
	self:CampaignLog("StartOriginalCampaignOnce fired, players=" .. tostring(self:GetPlayerCount()) .. ", missionIdx=" .. tostring(self._fc3MissionIdx) .. " (" .. tostring(entry and entry.name) .. ")")
	if (entry == nil) then return end
	if (entry.spawn ~= nil and entry.spawn ~= "") then
		if (self._fc3TeleportReadyCb == nil) then
			self._fc3TeleportReadyCb = CScriptCallbackSystem_GetInstance():RegisterGenericCallback(self, "OnCampaignTeleportReady", "DominoGameReady")
		end
		if (self._fc3TeleportTimer == nil) then
			self._fc3TeleportTimer = CDominoDelayManager_GetInstance():CreateDelay(4, self, "OnCampaignTeleportTimeout")
			if (self._fc3TeleportTimer ~= nil) then
				CDominoDelayManager_GetInstance():SendCommand(self._fc3TeleportTimer, "start")
			end
		end
		local localId = GetLocalPlayerId()
		local teleportedAny = false
		for slot = 0, 3 do
			local p = GetPlayerInSlot(slot)
			if (p ~= nil and p ~= GetInvalidEntityId() and CAPI_Entity.IsEntityLoaded(p)) then
				local isLocal = (p == localId)
				local tok, terr = pcall(function() CAPI_Entity.TeleportEntity(p, entry.spawn, isLocal, isLocal) end)
				self:CampaignLog("TeleportEntity(slot=" .. tostring(slot) .. ", id=" .. tostring(p) .. ", dest=" .. tostring(entry.spawn) .. ", stream=" .. tostring(isLocal) .. ") ok=" .. tostring(tok) .. " err=" .. tostring(terr))
				if (tok) then teleportedAny = true end
			end
		end
		if (not teleportedAny) then
			self:CampaignLog("No loaded player teleported; activating mission directly.")
			self:ActivateCurrentCampaignMission()
		end
	else
		self:ActivateCurrentCampaignMission()
	end
end

function EnableInitialSpawn:OnCampaignTeleportReady()
	self:CampaignLog("OnCampaignTeleportReady (DominoGameReady) received.")
	self:ActivateCurrentCampaignMission()
end

function EnableInitialSpawn:OnCampaignTeleportTimeout()
	self:CampaignLog("OnCampaignTeleportTimeout (4s fallback) fired.")
	self:ActivateCurrentCampaignMission()
end

function EnableInitialSpawn:ActivateCurrentCampaignMission()
	if (self._fc3TeleportReadyCb ~= nil) then
		CScriptCallbackSystem_GetInstance():RemoveGenericCallback("DominoGameReady", self._fc3TeleportReadyCb)
		self._fc3TeleportReadyCb = nil
	end
	if (self._fc3ActivatingIdx == self._fc3MissionIdx) then return end
	self._fc3ActivatingIdx = self._fc3MissionIdx
	local entry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
	if (entry == nil) then return end
	local ok, err = pcall(function()
		if (CMissionManager == nil) then
			self:CampaignLog("ERROR: CMissionManager global is nil")
			return
		end
		local mgr = CMissionManager.GetInstance()
		self:CampaignLog("ActivateCurrentCampaignMission idx=" .. tostring(self._fc3MissionIdx) .. " (" .. tostring(entry.name) .. ") mgr=" .. tostring(mgr))
		if (mgr == nil) then return end
		local spawnArg = (entry.spawn ~= nil and entry.spawn ~= "" and entry.spawn) or GetInvalidEntityId()
		local mid = mgr:RegisterMission(entry.script, "", -1, spawnArg, false, true, false, false, "mission")
		self._fc3CurrentMissionId = mid
		self:CampaignLog("RegisterMission(" .. tostring(entry.name) .. ") -> id=" .. tostring(mid) .. ", stateBefore=" .. tostring(mgr:GetMissionState(mid)))
		mgr:SetMissionState(mid, "Running")
		self:CampaignLog("State after SetMissionState(Running): " .. tostring(mgr:GetMissionState(mid)))
		if (self._fc3CompleteCb ~= nil and self._fc3CompleteMid ~= nil) then
			mgr:RemoveDominoEvent(self._fc3CompleteMid, self._fc3CompleteCb, "Completed")
			self._fc3CompleteCb = nil
		end
		self._fc3CompleteMid = mid
		self._fc3CompleteCb = mgr:RegisterDominoEvent(mid, self, "OnCampaignMissionCompleted", "Completed")
		if (entry.firstBlockId ~= nil) then
			local bmid = mgr:GetWayPointMissionId(entry.firstBlockId)
			self:CampaignLog("FirstBlock(" .. tostring(entry.firstBlockId) .. ") wayPointMid=" .. tostring(bmid) .. " state=" .. tostring(mgr:GetMissionState(bmid)))
		end
	end)
	if (not ok) then
		self:CampaignLog("PCALL ERROR in ActivateCurrentCampaignMission: " .. tostring(err))
	end
end

function EnableInitialSpawn:OnCampaignMissionCompleted()
	pcall(function()
		local mgr = CMissionManager.GetInstance()
		if (mgr ~= nil and self._fc3CompleteCb ~= nil and self._fc3CompleteMid ~= nil) then
			mgr:RemoveDominoEvent(self._fc3CompleteMid, self._fc3CompleteCb, "Completed")
		end
	end)
	self._fc3CompleteCb = nil
	self._fc3CompleteMid = nil
	local finishedEntry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
	self._fc3MissionIdx = (self._fc3MissionIdx or 1) + 1
	self:SaveCampaignIndex(self._fc3MissionIdx)
	local nextEntry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
	self:CampaignLog("Mission Completed: " .. tostring(finishedEntry and finishedEntry.name) .. " -> Advancing to idx=" .. tostring(self._fc3MissionIdx) .. " (" .. tostring(nextEntry and nextEntry.name) .. ")")
	if (nextEntry ~= nil) then
		self:ActivateCurrentCampaignMission()
	else
		self:CampaignLog("Campaign complete! All missions finished.")
	end
end

export = EnableInitialSpawn
EnableInitialSpawn = nil