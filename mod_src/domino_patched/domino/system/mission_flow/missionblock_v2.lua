-- [FC3SeamlessCoop] Auto-patched by domino_patcher.py (auto_register_unscanned_missionblock)
-- DOMINO REFLECTION BOX START
--
-- <Display Category="Missions" Text="MissionBlock_v2" DisplayName="MissionBlock"/>
--
-- <ContextHelp><![CDATA[
--		Initialize: let the system know this mission exist (old scan)
--		Enable:  pre caching.
--		Activate: Go! the layer will load when the player gets in.
--		Deactivate: shutdown the mission but keeps entities around.
--		Disable: hard remove entities on the layer.
--
--	-----Gym-----
--	World: FC3_Domino
--	Map: DominoGym_Mission2
--	Layer: Main
--
--  ]]></ContextHelp>
--
-- <ControlIn  Name="Initialize">
--	<LinkRule severity="INFO">
--		<Target anchor="Initialized"/>
--	</LinkRule>
-- </ControlIn>
-- <ControlIn  Name="Enable">
--	<LinkRule>
--		<Target anchor="missionBlockId"/>
--	</LinkRule>
--	<LinkRule severity="WARNING">
--		<Target anchor="Enabled"/>
--	</LinkRule>
-- </ControlIn>
-- <ControlIn  Name="Activate">
--	<LinkRule>
--		<Target anchor="missionBlockId"/>
--		<Target anchor="missionScript"/>
--	</LinkRule>
--	<LinkRule severity="INFO">
--		<Target anchor="Running"/>
--		<Target anchor="Completed"/>
--		<Target anchor="Failed"/>
--	</LinkRule>
-- </ControlIn>
-- <ControlIn  Name="Deactivate">
--	<LinkRule>
--		<Target anchor="missionBlockId"/>
--		<Target anchor="missionScript"/>
--	</LinkRule>
-- </ControlIn>
-- <ControlIn  Name="Disable">
--	<LinkRule>
--		<Target anchor="missionBlockId"/>
--		<Target anchor="missionScript"/>
--	</LinkRule>
-- </ControlIn>
--
-- <DataIn	Name="missionBlockId"   Type="Nomad|missionblock"/>
-- <DataIn	Name="missionScript"    Type="Core|boxclass"/>
-- <DataIn	Name="spawnPoint"       Type="Nomad|entity"/>
-- <DataIn	Name="endSpawnPoint"    Type="Nomad|entity"/>
--
-- <ControlOut Name="Initialized"/>
-- <ControlOut Name="Enabled"/>
-- <ControlOut Name="Completed" Delayed="true"/>
-- <ControlOut Name="Failed"    Delayed="true"/>
--
-- DOMINO REFLECTION BOX END


MissionBlock = {
}

function MissionBlock:Create(cbox)
end

function MissionBlock:Init(cbox)
	self.scriptOwner = cbox:GetParentEntity();
	self.callidWpComplete = nil;
	self.callidWpFail = nil;
	self.missionId = nil;
	self.spawnPoint = GetInvalidEntityId();
	self.endSpawnPoint = GetInvalidEntityId();
end

function MissionBlock:ShutDown()
	self:StopListeningEvents();
	self.missionId = nil;
	self.scriptOwner = nil;
end

function MissionBlock:Initialize()
	if (self:CheckInputs() and self.missionId == nil) then
		self.missionId = CMissionManager.GetInstance():RegisterMissionBlock(self.scriptOwner, self.missionBlockId, self.missionScript, self.spawnPoint, self.endSpawnPoint);
	end
	if (self.Initialized ~= DummyFunction) then
		--System:Trace("Calling Initialized");
	    self:Initialized();
    else
		--System:Trace("Calling ScanComplete");
		CMissionManager.GetInstance():ScanComplete(self.scriptOwner);
    end
end

function MissionBlock:Enable()
    if (self.missionId == nil) then
        self.missionId = CMissionManager.GetInstance():GetWayPointMissionId(self.missionBlockId);
    end
	if(self.missionBlockId ~= nil) then
    	local state = CMissionManager.GetInstance():GetMissionState(self.missionId);
		if (state ~= "Enabled") then
		    if ((state == "Locked") or (state == "Failed")) then
    			CMissionManager.GetInstance():SetMissionState(self.missionId, "Enabled");
    			state = "Enabled";
    		elseif (state == "Invalid") then --assert
    			System:Warning("MissionBlock {"..tostring(self.missionId).."} is Unregistered on Start. Did you initialize it ?");
    		else
    			System:Warning("MissionBlock {"..tostring(self.missionId).."} is not in a state {"..state.."} where it can be enabled");
    		end
    	end
	else
		System:Warning("missionBlockId input is nil.")
    end
	self:Enabled();
end

function MissionBlock:Activate()
    if (self.missionId == nil) then
        self.missionId = CMissionManager.GetInstance():GetWayPointMissionId(self.missionBlockId);
    end
	if (self:CheckInputs()) then
		local state = CMissionManager.GetInstance():GetMissionState(self.missionId);
		-- [FC3SeamlessCoop] Auto-register MissionBlock if parent mission Scan() did not pre-initialize it in FCXCoop
		if (state == "Invalid") then
			self.missionId = CMissionManager.GetInstance():RegisterMissionBlock(self.scriptOwner, self.missionBlockId, self.missionScript, self.spawnPoint, self.endSpawnPoint);
			state = CMissionManager.GetInstance():GetMissionState(self.missionId);
		end
		-- if already 'Running' may come from a savegame flow. So send the SetState
		if ((state == "Locked") or (state == "Enabled") or (state == "Failed") or (state == "Running")) then
			CMissionManager.GetInstance():SetMissionState(self.missionId, "Running");
			state = "Running";
		end
		--if ((state == "Running") or (state == "Enabled")) then
		if ((state == "Running")) then
			self:ListenToEvents();
		elseif (state == "Completed") then --PASS THROUGH
			self:Completed();
		--elseif (state == "Failed") then --PASS THROUGH
		--    self:Failed();
		elseif (state == "Invalid") then --assert
			System:Warning("MissionBlock {"..tostring(self.missionId).."} is Unregistered on Start. Did you initialize it ?");
		end
	end
end

function MissionBlock:Deactivate()
    if (self.missionId == nil) then
        self.missionId = CMissionManager.GetInstance():GetWayPointMissionId(self.missionBlockId);
    end
	if (self:CheckInputs()) then
		local state = CMissionManager.GetInstance():GetMissionState(self.missionId);
		if ((state == "Running") or (state == "Enabled")) then
			CMissionManager.GetInstance():SetMissionState(self.missionId, "Locked");
		else
			System:Warning("Disabling a missionblock while it's not running is not allowed...something went wrong in the flow. Current state {"..tostring(state).."}.");
		end
	end
end

function MissionBlock:Disable()
    if (self.missionId == nil) then
        self.missionId = CMissionManager.GetInstance():GetWayPointMissionId(self.missionBlockId);
    end
	if (self:CheckInputs()) then
		local state = CMissionManager.GetInstance():GetMissionState(self.missionId);
		if ((state == "Running") or (state == "Enabled")) then
			CMissionManager.GetInstance():SetMissionState(self.missionId, "Locked");
			CMissionManager.GetInstance():DisableMissionBlock(self.missionId);
		else
			System:Warning("Disabling a missionblock while it's not running is not allowed...something went wrong in the flow. Current state {"..tostring(state).."}.");
		end
	end
end

function MissionBlock:ListenToEvents()
	if ((self.callidWpComplete == nil) and (self.Completed ~= DummyFunction)) then
		self.callidWpComplete = CMissionManager.GetInstance():RegisterDominoEvent(self.missionId, self, "Event_Completed", "Completed");
	end
	if ((self.callidWpFail == nil) and (self.Failed ~= DummyFunction)) then
		self.callidWpFail = CMissionManager.GetInstance():RegisterDominoEvent(self.missionId, self, "Event_Failed", "Failed");
	end
end

function MissionBlock:StopListeningEvents()
	if (self.callidWpComplete ~= nil) then
		CMissionManager.GetInstance():RemoveDominoEvent(self.missionId, self.callidWpComplete, "Completed");
		self.callidWpComplete = nil;
	end
	if (self.callidWpFail ~= nil) then
		CMissionManager.GetInstance():RemoveDominoEvent(self.missionId, self.callidWpFail, "Failed");
		self.callidWpFail = nil;
	end
end


function MissionBlock:Event_Completed()
	self:StopListeningEvents();
	self:Completed();
end

function MissionBlock:Event_Failed()
	self:StopListeningEvents();
	self:Failed();
end

function MissionBlock:CheckInputs()
	if(self.missionBlockId == nil) then
		System:Warning("missionBlockId input is nil.")
		return false;
	end
	if(self.missionScript == nil) then
		System:Warning("missionScript input is nil.")
		return false;
	end
	return true;
end

export = MissionBlock;
MissionBlock = nil;

