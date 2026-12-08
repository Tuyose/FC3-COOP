#!/usr/bin/env python3
"""
Automated Domino Lua Campaign Co-op Patcher for Far Cry 3.

Scans unpacked Dunia 2 Domino Lua scripts (from work/patch and optionally work/fc3_main),
applies deterministic, syntax-validated co-op campaign patches, and writes modified scripts
into mod_src/domino_patched/ (preserving relative paths for Gibbed.Dunia2.Pack).
"""
import argparse
import hashlib
import json
import pathlib
import re
import sys
from luaparser import ast as lua_ast

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent

# Rule 1: Unlock FCXCoop game-mode gates that route Co-op to DummyFunction while SinglePlayer
# routes to a real handler (e.g., fc3_master.fc3_master.lua L1084-1085).
GAMEMODE_COOP_GATE_RE = re.compile(
    r"(?P<indent>[ \t]*)(?P<var>[A-Za-z0-9_]+)\.FCXSingle\s*=\s*(?P<handler>self\.[A-Za-z0-9_]+)\s*;\r?\n"
    r"(?P=indent)(?P=var)\.FCXCoop\s*=\s*DummyFunction\s*;",
    re.MULTILINE,
)

PATCH_BANNER = "-- [FC3SeamlessCoop] Auto-patched by domino_patcher.py"


EIS_MISSION_BOOT = """
local FC3_CAMPAIGN_CHAIN = {
\t{ name = "CH01_JAS_020", script = "Domino/user/fc3/FC3_MainMissions/JAS_020/JAS_020_MAIN.JAS_020_MAIN.lua", spawn = "2074483800657629244", firstBlockId = "138243681322778", firstBlockScript = "Domino/user/fc3/FC3_MainMissions/JAS_020/JAS_020_B05C/JAS_020_B05C.JAS_020_B05C.lua" },
\t{ name = "CH02_JAS_060", script = "Domino/user/fc3/FC3_MainMissions/JAS_060/JAS_060_MAIN.JAS_060_MAIN.lua", spawn = "2074523898549912232" },
\t{ name = "CH02_DOC_020", script = "Domino/user/fc3/FC3_MainMissions/DOC_020/DOC_020_MAIN.DOC_020_MAIN.lua", spawn = "" },
\t{ name = "CH02_JAS_080", script = "Domino/user/fc3/FC3_MainMissions/JAS_080/JAS_080_MAIN.JAS_080_MAIN.lua", spawn = "" },
\t{ name = "CH02_JAS_100", script = "Domino/user/fc3/FC3_MainMissions/JAS_100/JAS_100_MAIN.JAS_100_MAIN.lua", spawn = "" },
\t{ name = "CH03_DEN_020", script = "Domino/user/fc3/FC3_MainMissions/DEN_020/DEN_020_MAIN.DEN_020_MAIN.lua", spawn = "" },
\t{ name = "CH03_JAS_110", script = "Domino/user/fc3/FC3_MainMissions/JAS_110/JAS_110_MAIN.JAS_110_MAIN.lua", spawn = "" },
\t{ name = "CH03_DEN_040", script = "Domino/user/fc3/FC3_MainMissions/DEN_040/DEN_040_MAIN.DEN_040_MAIN.lua", spawn = "" },
\t{ name = "CH03_JAS_130", script = "Domino/user/fc3/FC3_MainMissions/JAS_130/JAS_130_MAIN.JAS_130_MAIN.lua", spawn = "2073760458575211954" },
\t{ name = "CH04_CIT_010", script = "Domino/user/fc3/FC3_MainMissions/CIT_010/CIT_010_MAIN.CIT_010_MAIN.lua", spawn = "" },
\t{ name = "CH04_DOC_030", script = "Domino/user/fc3/FC3_MainMissions/DOC_030/DOC_030_MAIN.DOC_030_MAIN.lua", spawn = "2077949183133758799" },
\t{ name = "CH05_WIL_020", script = "Domino/user/fc3/FC3_MainMissions/WIL_020/WIL_020_MAIN.WIL_020_MAIN.lua", spawn = "" },
\t{ name = "CH05_JAS_140", script = "Domino/user/fc3/FC3_MainMissions/JAS_140/JAS_140_MAIN.JAS_140_MAIN.lua", spawn = "" },
\t{ name = "CH05_WIL_040", script = "Domino/user/fc3/FC3_MainMissions/WIL_040/WIL_040_MAIN.WIL_040_MAIN.lua", spawn = "" },
\t{ name = "CH05_WIL_050", script = "Domino/user/fc3/FC3_MainMissions/WIL_050/WIL_050_MAIN.WIL_050_MAIN.lua", spawn = "" },
\t{ name = "CH06_BAM_020", script = "Domino/user/fc3/FC3_MainMissions/BAM_020/BAM_020_MAIN.BAM_020_MAIN.lua", spawn = "" },
\t{ name = "CH06_BAM_030", script = "Domino/user/fc3/FC3_MainMissions/BAM_030/BAM_030_MAIN.BAM_030_MAIN.lua", spawn = "" },
\t{ name = "CH06_BAM_040", script = "Domino/user/fc3/FC3_MainMissions/BAM_040/BAM_040_MAIN.BAM_040_MAIN.lua", spawn = "" },
\t{ name = "CH06_BAM_055", script = "Domino/user/fc3/FC3_MainMissions/BAM_055/BAM_055_MAIN.BAM_055_MAIN.lua", spawn = "" },
\t{ name = "CH06_BAM_060", script = "Domino/user/fc3/FC3_MainMissions/BAM_060/BAM_060_MAIN.BAM_060_MAIN.lua", spawn = "" },
\t{ name = "CH07_JAS_150", script = "Domino/user/fc3/FC3_MainMissions/JAS_150/JAS_150_MAIN.JAS_150_MAIN.lua", spawn = "2074646353501232403" },
\t{ name = "CH07_JAS_160", script = "Domino/user/fc3/FC3_MainMissions/JAS_160/JAS_160_MAIN.JAS_160_MAIN.lua", spawn = "2074732278990248690" },
\t{ name = "CH07_CIT_020", script = "Domino/user/fc3/FC3_MainMissions/CIT_020/CIT_020_MAIN.CIT_020_MAIN.lua", spawn = "" },
\t{ name = "CH07_CIT_030", script = "Domino/user/fc3/FC3_MainMissions/CIT_030/CIT_030_MAIN.CIT_030_MAIN.lua", spawn = "" },
\t{ name = "CH07_CIT_050", script = "Domino/user/fc3/FC3_MainMissions/CIT_050/CIT_050_MAIN.CIT_050_MAIN.lua", spawn = "2076679687949530071" },
\t{ name = "CH07_WIL_060", script = "Domino/user/fc3/FC3_MainMissions/WIL_060/WIL_060_MAIN.WIL_060_MAIN.lua", spawn = "2078544024410588231" },
\t{ name = "CH08_JAS_170", script = "Domino/user/fc3/FC3_MainMissions/JAS_170/JAS_170_MAIN.JAS_170_MAIN.lua", spawn = "2072407579090229546" },
\t{ name = "CH08_HOY_010", script = "Domino/user/fc3/FC3_MainMissions/HOY_010/HOY_010_MAIN.HOY_010_MAIN.lua", spawn = "" },
\t{ name = "CH08_HOY_020", script = "Domino/user/fc3/FC3_MainMissions/HOY_020/HOY_020_MAIN.HOY_020_MAIN.lua", spawn = "" },
\t{ name = "CH08_JAS_190", script = "Domino/user/fc3/FC3_MainMissions/JAS_190/JAS_190_MAIN.JAS_190_MAIN.lua", spawn = "2073663011622495937" },
\t{ name = "CH08_JAS_200", script = "Domino/user/fc3/FC3_MainMissions/JAS_200/JAS_200_MAIN.JAS_200_MAIN.lua", spawn = "" },
\t{ name = "CH08_JAS_210", script = "Domino/user/fc3/FC3_MainMissions/JAS_210/JAS_210_MAIN.JAS_210_MAIN.lua", spawn = "" },
\t{ name = "CH09_SAM_015", script = "Domino/user/fc3/FC3_MainMissions/SAM_015/SAM_015_MAIN.SAM_015_MAIN.lua", spawn = "" },
\t{ name = "CH09_SAM_020", script = "Domino/user/fc3/FC3_MainMissions/SAM_020/SAM_020_MAIN.SAM_020_MAIN.lua", spawn = "" },
\t{ name = "CH09_JAS_220", script = "Domino/user/fc3/FC3_MainMissions/JAS_220/JAS_220_MAIN.JAS_220_MAIN.lua", spawn = "" },
\t{ name = "CH09_HOY_040", script = "Domino/user/fc3/FC3_MainMissions/HOY_040/HOY_040_MAIN.HOY_040_MAIN.lua", spawn = "" },
\t{ name = "CH10_JAS_230", script = "Domino/user/fc3/FC3_MainMissions/JAS_230/JAS_230_MAIN.JAS_230_MAIN.lua", spawn = "2074730439441920422" },
\t{ name = "CH10_JAS_240", script = "Domino/user/fc3/FC3_MainMissions/JAS_240/JAS_240_MAIN.JAS_240_MAIN.lua", spawn = "2074631723624174143" },
}

function EnableInitialSpawn:CampaignLog(msg, truncate)
\tpcall(function()
\t\tlocal mode = (truncate == true and "w") or "a"
\t\tlocal f = io.open("fc3_coop_lua.log", mode)
\t\tif (f ~= nil) then
\t\t\tf:write(tostring(msg) .. "\\n")
\t\t\tf:close()
\t\tend
\tend)
end

function EnableInitialSpawn:LoadCampaignIndex()
\tlocal idx = 1
\tpcall(function()
\t\tlocal f = io.open("fc3_coop_campaign_state.txt", "r")
\t\tif (f ~= nil) then
\t\t\tlocal raw = f:read("*all")
\t\t\tf:close()
\t\t\tlocal n = tonumber(raw)
\t\t\tif (n ~= nil and n >= 1 and n <= #FC3_CAMPAIGN_CHAIN) then
\t\t\t\tidx = math.floor(n)
\t\t\tend
\t\tend
\tend)
\treturn idx
end

function EnableInitialSpawn:SaveCampaignIndex(idx)
\tpcall(function()
\t\tlocal f = io.open("fc3_coop_campaign_state.txt", "w")
\t\tif (f ~= nil) then
\t\t\tf:write(tostring(idx) .. "\\n")
\t\t\tf:close()
\t\tend
\tend)
end

function EnableInitialSpawn:StartOriginalCampaignOnce()
\tif (self._fc3CampaignStarted == true) then return end
\tself._fc3CampaignStarted = true
\tself._fc3MissionIdx = self:LoadCampaignIndex()
\tself._fc3ActivatingIdx = nil
\tlocal entry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
\tself:CampaignLog("=== FC3SeamlessCoop Campaign Boot ===", true)
\tself:CampaignLog("StartOriginalCampaignOnce fired, players=" .. tostring(self:GetPlayerCount()) .. ", missionIdx=" .. tostring(self._fc3MissionIdx) .. " (" .. tostring(entry and entry.name) .. ")")
\tif (entry == nil) then return end
\tif (entry.spawn ~= nil and entry.spawn ~= "") then
\t\tif (self._fc3TeleportReadyCb == nil) then
\t\t\tself._fc3TeleportReadyCb = CScriptCallbackSystem_GetInstance():RegisterGenericCallback(self, "OnCampaignTeleportReady", "DominoGameReady")
\t\tend
\t\tif (self._fc3TeleportTimer == nil) then
\t\t\tself._fc3TeleportTimer = CDominoDelayManager_GetInstance():CreateDelay(4, self, "OnCampaignTeleportTimeout")
\t\t\tif (self._fc3TeleportTimer ~= nil) then
\t\t\t\tCDominoDelayManager_GetInstance():SendCommand(self._fc3TeleportTimer, "start")
\t\t\tend
\t\tend
\t\tlocal localId = GetLocalPlayerId()
\t\tlocal teleportedAny = false
\t\tfor slot = 0, 3 do
\t\t\tlocal p = GetPlayerInSlot(slot)
\t\t\tif (p ~= nil and p ~= GetInvalidEntityId() and CAPI_Entity.IsEntityLoaded(p)) then
\t\t\t\tlocal isLocal = (p == localId)
\t\t\t\tlocal tok, terr = pcall(function() CAPI_Entity.TeleportEntity(p, entry.spawn, isLocal, isLocal) end)
\t\t\t\tself:CampaignLog("TeleportEntity(slot=" .. tostring(slot) .. ", id=" .. tostring(p) .. ", dest=" .. tostring(entry.spawn) .. ", stream=" .. tostring(isLocal) .. ") ok=" .. tostring(tok) .. " err=" .. tostring(terr))
\t\t\t\tif (tok) then teleportedAny = true end
\t\t\tend
\t\tend
\t\tif (not teleportedAny) then
\t\t\tself:CampaignLog("No loaded player teleported; activating mission directly.")
\t\t\tself:ActivateCurrentCampaignMission()
\t\tend
\telse
\t\tself:ActivateCurrentCampaignMission()
\tend
end

function EnableInitialSpawn:OnCampaignTeleportReady()
\tself:CampaignLog("OnCampaignTeleportReady (DominoGameReady) received.")
\tself:ActivateCurrentCampaignMission()
end

function EnableInitialSpawn:OnCampaignTeleportTimeout()
\tself:CampaignLog("OnCampaignTeleportTimeout (4s fallback) fired.")
\tself:ActivateCurrentCampaignMission()
end

function EnableInitialSpawn:ActivateCurrentCampaignMission()
\tif (self._fc3TeleportReadyCb ~= nil) then
\t\tCScriptCallbackSystem_GetInstance():RemoveGenericCallback("DominoGameReady", self._fc3TeleportReadyCb)
\t\tself._fc3TeleportReadyCb = nil
\tend
\tif (self._fc3ActivatingIdx == self._fc3MissionIdx) then return end
\tself._fc3ActivatingIdx = self._fc3MissionIdx
\tlocal entry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
\tif (entry == nil) then return end
\tlocal ok, err = pcall(function()
\t\tif (CMissionManager == nil) then
\t\t\tself:CampaignLog("ERROR: CMissionManager global is nil")
\t\t\treturn
\t\tend
\t\tlocal mgr = CMissionManager.GetInstance()
\t\tself:CampaignLog("ActivateCurrentCampaignMission idx=" .. tostring(self._fc3MissionIdx) .. " (" .. tostring(entry.name) .. ") mgr=" .. tostring(mgr))
\t\tif (mgr == nil) then return end
\t\tlocal spawnArg = (entry.spawn ~= nil and entry.spawn ~= "" and entry.spawn) or GetInvalidEntityId()
\t\tlocal mid = mgr:RegisterMission(entry.script, "", -1, spawnArg, false, true, false, false, "mission")
\t\tself._fc3CurrentMissionId = mid
\t\tself:CampaignLog("RegisterMission(" .. tostring(entry.name) .. ") -> id=" .. tostring(mid) .. ", stateBefore=" .. tostring(mgr:GetMissionState(mid)))
\t\tmgr:SetMissionState(mid, "Running")
\t\tself:CampaignLog("State after SetMissionState(Running): " .. tostring(mgr:GetMissionState(mid)))
\t\tif (self._fc3CompleteCb ~= nil and self._fc3CompleteMid ~= nil) then
\t\t\tmgr:RemoveDominoEvent(self._fc3CompleteMid, self._fc3CompleteCb, "Completed")
\t\t\tself._fc3CompleteCb = nil
\t\tend
\t\tself._fc3CompleteMid = mid
\t\tself._fc3CompleteCb = mgr:RegisterDominoEvent(mid, self, "OnCampaignMissionCompleted", "Completed")
\t\tif (entry.firstBlockId ~= nil) then
\t\t\tlocal bmid = mgr:GetWayPointMissionId(entry.firstBlockId)
\t\t\tself:CampaignLog("FirstBlock(" .. tostring(entry.firstBlockId) .. ") wayPointMid=" .. tostring(bmid) .. " state=" .. tostring(mgr:GetMissionState(bmid)))
\t\tend
\tend)
\tif (not ok) then
\t\tself:CampaignLog("PCALL ERROR in ActivateCurrentCampaignMission: " .. tostring(err))
\tend
end

function EnableInitialSpawn:OnCampaignMissionCompleted()
\tpcall(function()
\t\tlocal mgr = CMissionManager.GetInstance()
\t\tif (mgr ~= nil and self._fc3CompleteCb ~= nil and self._fc3CompleteMid ~= nil) then
\t\t\tmgr:RemoveDominoEvent(self._fc3CompleteMid, self._fc3CompleteCb, "Completed")
\t\tend
\tend)
\tself._fc3CompleteCb = nil
\tself._fc3CompleteMid = nil
\tlocal finishedEntry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
\tself._fc3MissionIdx = (self._fc3MissionIdx or 1) + 1
\tself:SaveCampaignIndex(self._fc3MissionIdx)
\tlocal nextEntry = FC3_CAMPAIGN_CHAIN[self._fc3MissionIdx]
\tself:CampaignLog("Mission Completed: " .. tostring(finishedEntry and finishedEntry.name) .. " -> Advancing to idx=" .. tostring(self._fc3MissionIdx) .. " (" .. tostring(nextEntry and nextEntry.name) .. ")")
\tif (nextEntry ~= nil) then
\t\tself:ActivateCurrentCampaignMission()
\telse
\t\tself:CampaignLog("Campaign complete! All missions finished.")
\tend
end
"""


def patch_enable_initial_spawn(text: str) -> tuple[str, list[str]]:
    """Switch EnableInitialSpawn to base-game ammo & launch JAS_020_MAIN via CMissionManager once players spawn."""
    if "StartOriginalCampaignOnce" in text:
        return text, []
    if "EnableUnlimitedAmmo(1)" not in text:
        return text, []
    out = text.replace("EnableUnlimitedAmmo(1)", "EnableUnlimitedAmmo(0) -- [FC3SeamlessCoop] base-game ammo", 1)
    out = out.replace(
        "\tself.totalPlayerCount = self:GetPlayerCount()",
        "\tself.totalPlayerCount = self:GetPlayerCount()\n"
        "\tif (self.totalPlayerCount >= 1 and self._fc3CampaignStarted ~= true) then\n"
        "\t\tself:StartOriginalCampaignOnce()\n"
        "\tend",
        1,
    )
    out = out.replace(
        "export = EnableInitialSpawn",
        EIS_MISSION_BOOT + "\nexport = EnableInitialSpawn",
        1,
    )
    return out, ["base_game_ammo_progression", "boot_jas020_via_cmissionmanager"]


def patch_rook_islands_master_graph(text: str) -> tuple[str, list[str]]:
    """Wire FC3_Master (original seamless campaign Chapters 01-10) into Rook Islands' top-level User Graph."""
    if "fc3_master.fc3_master.lua" in text:
        return text, []
    if 'cbox:RegisterBox("Domino/Library/Coop/Mission.EnableInitialSpawn.lua");' not in text:
        return text, []
    if "function export:f_3_PlayersSpawned()" not in text:
        return text, []

    out = text
    # 1. Preload FC3_Master in LuaDependencies()
    out = out.replace(
        "    local luaDepTable = {\n    };",
        '    local luaDepTable = {\n        "Domino/user/fc3/fc3_master/fc3_master.fc3_master.lua",\n    };',
        1,
    )
    # 2. Register FC3_Master + Print_v2 boxes in Create(cbox)
    out = out.replace(
        '        cbox:RegisterBox("Domino/System/SetTimeOfDay.lua");',
        '        cbox:RegisterBox("Domino/System/SetTimeOfDay.lua");\n'
        '        cbox:RegisterBox("Domino/System/Print_v2.lua");\n'
        '        cbox:RegisterBox("Domino/user/fc3/fc3_master/fc3_master.fc3_master.lua");',
        1,
    )
    # 3. Instantiate FC3_Master in Init(cbox) and connect BOTH Out and PlayersSpawned -> f_3_PlayersSpawned
    out = out.replace(
        "    l0.Out = DummyFunction;\n    l0.PlayersSpawned = DummyFunction;",
        "    l0.Out = self.f_3_PlayersSpawned;\n"
        "    l0.PlayersSpawned = self.f_3_PlayersSpawned;\n"
        "    self._fc3MasterStarted = false;\n"
        '    self[99] = cbox:CreateBox("Domino/user/fc3/fc3_master/fc3_master.fc3_master.lua");\n'
        "    l0 = self[99];\n"
        "    l0._graph = self;",
        1,
    )
    # 4. Boot FC3_Master:In() once players spawn (one-shot guarded, with visible on-screen confirmation)
    out = out.replace(
        "function export:f_3_PlayersSpawned()\n    local l0;\n    self = self._graph;",
        "function export:f_3_PlayersSpawned()\n"
        "    local l0;\n"
        "    self = self._graph;\n"
        "    if (self._fc3MasterStarted == true) then return end;\n"
        "    self._fc3MasterStarted = true;",
        1,
    )
    out = out.replace(
        "    l0:SetTimeOfDay();\nend;",
        "    l0:SetTimeOfDay();\n"
        '    l0 = Boxes[GetPathID("Domino/System/Print_v2.lua")];\n'
        '    l0.str = "FC3SeamlessCoop: Booting Original Campaign (FC3_Master)...";\n'
        "    l0.duration = 6;\n"
        '    l0.color = "green";\n'
        "    l0._graph = self;\n"
        "    l0.PrintedToScreen = DummyFunction;\n"
        "    l0.PrintedToConsole = DummyFunction;\n"
        "    l0.PrintedToFile = DummyFunction;\n"
        "    l0.Error = DummyFunction;\n"
        "    l0:ToScreen();\n"
        "    l0 = self[99];\n"
        "    l0:In();\n"
        "end;",
        1,
    )

    if out == text:
        return text, []
    return out, ["wire_fc3_master_user_graph"]


def patch_waiting_play_game(text: str) -> tuple[str, list[str]]:
    """Ensure WaitingPlayGame does not stall in FCXCoop after the Co-op loading screen finishes."""
    if "WaitingPlayGameBox = {" not in text:
        return text, []
    if 'GetCurrentGameModeName() == "FCXCoop"' in text:
        return text, []
    target = "if (IsWaitingPlayGame(self.WillSendPlayGame)) then"
    if target not in text:
        return text, []
    out = text.replace(
        target,
        'if ((GetCurrentGameModeName ~= nil and GetCurrentGameModeName() == "FCXCoop") or IsWaitingPlayGame(self.WillSendPlayGame)) then',
        1,
    )
    return out, ["fix_waitingplaygame_fcxcoop"]


def patch_missionblock_v2(text: str) -> tuple[str, list[str]]:
    """Auto-register MissionBlock_v2 when Activate() is called before a parent Scan() in FCXCoop."""
    if "CMissionManager.GetInstance():RegisterMissionBlock" not in text:
        return text, []
    if "function MissionBlock:Activate()" not in text:
        return text, []
    if "-- [FC3SeamlessCoop] Auto-register MissionBlock" in text:
        return text, []
    target = "\t\tlocal state = CMissionManager.GetInstance():GetMissionState(self.missionId);"
    if target not in text:
        return text, []
    replacement = (
        "\t\tlocal state = CMissionManager.GetInstance():GetMissionState(self.missionId);\n"
        "\t\t-- [FC3SeamlessCoop] Auto-register MissionBlock if parent mission Scan() did not pre-initialize it in FCXCoop\n"
        '\t\tif (state == "Invalid") then\n'
        "\t\t\tself.missionId = CMissionManager.GetInstance():RegisterMissionBlock(self.scriptOwner, self.missionBlockId, self.missionScript, self.spawnPoint, self.endSpawnPoint);\n"
        "\t\t\tstate = CMissionManager.GetInstance():GetMissionState(self.missionId);\n"
        "\t\tend"
    )
    out = text.replace(target, replacement, 1)
    return out, ["auto_register_unscanned_missionblock"]


def patch_lua_text(text: str) -> tuple[str, list[str]]:
    """Apply all deterministic campaign co-op rules to a Lua script. Returns (new_text, rules_applied)."""
    rules_applied: list[str] = []
    out = text

    def _unlock_coop_gate(m: re.Match) -> str:
        indent = m.group("indent")
        var = m.group("var")
        handler = m.group("handler")
        return (
            f"{indent}{var}.FCXSingle = {handler};\n"
            f"{indent}{var}.FCXCoop = {handler}; -- [FC3SeamlessCoop] unlocked SP campaign in Co-op"
        )

    out_new, count = GAMEMODE_COOP_GATE_RE.subn(_unlock_coop_gate, out)
    if count > 0:
        out = out_new
        rules_applied.append(f"unlock_fcxcoop_gate:{count}")

    # In fc3_master.fc3_master.lua: bypass the stalled FC3_PersistencyMaster:Initialize() gate
    # (which blocks forever without CPersistenceMgr in FCXCoop) and launch Chapter01 (JAS_020_MAIN)
    # directly so the seamless Chapter01 -> Chapter10 story chain starts immediately.
    if (
        "Starting /root: SYSTEM BOOT 3.0" in out
        and "self[53]:Activate()" not in out
        and "    l0 = self[1];\n    l0:Initialize();" in out
    ):
        out = out.replace(
            "    l0 = self[1];\n    l0:Initialize();",
            "    -- [FC3SeamlessCoop] Bypass stalled CPersistenceMgr gate & start seamless Chapter01 -> Chapter10\n"
            "    l0 = self[53];\n"
            "    l0:Initialize();\n"
            "    l0:Activate();\n"
            "    l0 = self[29];\n"
            "    l0:Activate();\n"
            "    l0 = self[31];\n"
            "    l0:Activate();",
            1,
        )
        rules_applied.append("bypass_persistency_boot_chapter01")

    out_eis, eis_rules = patch_enable_initial_spawn(out)
    if eis_rules:
        out = out_eis
        rules_applied.extend(eis_rules)

    out_wpg, wpg_rules = patch_waiting_play_game(out)
    if wpg_rules:
        out = out_wpg
        rules_applied.extend(wpg_rules)

    out_mb, mb_rules = patch_missionblock_v2(out)
    if mb_rules:
        out = out_mb
        rules_applied.extend(mb_rules)

    if rules_applied and PATCH_BANNER not in out:
        out = f"{PATCH_BANNER} ({', '.join(rules_applied)})\n" + out

    return out, rules_applied


def validate_lua_syntax(text: str, rel_path: str) -> None:
    """Validate Lua syntax via luaparser so broken Lua never enters patch.dat."""
    try:
        lua_ast.parse(text)
    except Exception as exc:
        raise SyntaxError(f"Lua syntax validation failed for {rel_path}: {exc}") from exc


def sha256_str(s: str) -> str:
    return hashlib.sha256(s.encode("utf-8", errors="replace")).hexdigest()


def run_patcher(source_dirs: list[pathlib.Path], out_dir: pathlib.Path, report_path: pathlib.Path) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    patched_files: list[dict] = []
    scanned = 0

    for src_root in source_dirs:
        if not src_root.exists():
            continue
        for lua_file in sorted(src_root.rglob("*.lua")):
            scanned += 1
            rel = lua_file.relative_to(src_root)
            try:
                original = lua_file.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue

            patched, rules = patch_lua_text(original)
            if not rules:
                continue

            # Validate Lua syntax before writing
            validate_lua_syntax(patched, str(rel))

            dst = out_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(patched, encoding="utf-8", newline="\n")

            patched_files.append({
                "source_root": src_root.name,
                "rel_path": str(rel).replace("\\", "/"),
                "rules": rules,
                "orig_sha256": sha256_str(original),
                "patched_sha256": sha256_str(patched),
            })

    report = {
        "scanned_lua_files": scanned,
        "patched_count": len(patched_files),
        "patched_files": patched_files,
    }
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    return report


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch Far Cry 3 Domino Lua scripts for Seamless Campaign Co-op.")
    ap.add_argument("--work-dir", default=str(REPO_ROOT / "work"), help="Unpacked archive root (contains patch/, fc3_main/)")
    ap.add_argument("--out-dir", default=str(REPO_ROOT / "mod_src" / "domino_patched"), help="Output directory for patched Lua")
    ap.add_argument("--report", default=str(REPO_ROOT / "build" / "domino_patch_report.json"), help="JSON report output path")
    ap.add_argument("--include-fc3-main", action="store_true", help="Also scan work/fc3_main if unpacked")
    args = ap.parse_args()

    work_dir = pathlib.Path(args.work_dir)
    sources = [work_dir / "patch"]
    if args.include_fc3_main and (work_dir / "fc3_main").exists():
        sources.append(work_dir / "fc3_main")

    report = run_patcher(sources, pathlib.Path(args.out_dir), pathlib.Path(args.report))
    print(f"[OK] Domino patcher scanned {report['scanned_lua_files']} Lua files -> patched {report['patched_count']} file(s).")
    for pf in report["patched_files"]:
        print(f"     - {pf['rel_path']} ({', '.join(pf['rules'])})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
