-- [FC3SeamlessCoop] Auto-patched by domino_patcher.py (fix_waitingplaygame_fcxcoop)

-- DOMINO REFLECTION BOX START
--
-- <Display Category="Flow" Text="WaitingPlayGame" DisplayName="WaitingPlayGame"/>
--  <ContextHelp><![CDATA[
--		During the loading process, outputs when engine reaches the WaitPlayGame operation (before hiding the loading screen).
--       This box outputs when:
--          - not in a loading screen
--          - or is disableScriptAutoRun
--          - or no mission is currently acknowledged
--          - or SendPlayGame from Domino is received
--
--	-----Gym-----
--	World: FC3_Domino
--	Map: DominoGym_Core
--	Layer: 0281
--
--  ]]></ContextHelp>
--
-- <ControlIn  Name="In">
--		<LinkRule severity="INFO">
--			<Target anchor="Out"/>
--		</LinkRule>
-- </ControlIn>
-- <ControlOut Name="Out" Delayed="True" />
-- <DataIn     Name="WillSendPlayGame"      Type="Core|bool" Default="True" />
--
-- DOMINO REFLECTION BOX END

WaitingPlayGameBox = {
};

function WaitingPlayGameBox:Create(cbox)
	cbox:RegisterLibrary("Domino/System/LuaLibraries/LuaLibEvents.lua");
end

function WaitingPlayGameBox:Init(cbox)
end

function WaitingPlayGameBox:ShutDown()
	LuaLibEvents:UnregisterGenericEvent(self, "OnWaitingPlayGame", "WaitingPlayGame");
end

function WaitingPlayGameBox:In()
    if(self.WillSendPlayGame == nil) then
        self.WillSendPlayGame = true;
    end
	
	if ((GetCurrentGameModeName ~= nil and GetCurrentGameModeName() == "FCXCoop") or IsWaitingPlayGame(self.WillSendPlayGame)) then
		self:OnWaitingPlayGame();
	else
    	LuaLibEvents:RegisterGenericEvent(self, "OnWaitingPlayGame", "WaitingPlayGame");
	end
end

function WaitingPlayGameBox:OnWaitingPlayGame()
	LuaLibEvents:UnregisterGenericEvent(self, "OnWaitingPlayGame", "WaitingPlayGame");
	self:Out();
end

export = WaitingPlayGameBox;
WaitingPlayGameBox = nil;

