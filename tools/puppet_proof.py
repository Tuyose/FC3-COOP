"""Proof build: spawn one extra human NPC in the single player campaign and move it every 0.1 s.

Builds dist/PuppetProofSkip only; installing is done separately with the launcher's install_mod().
Positions are shared with tools/bridge.py through two text files in the game bin.
"""
import shutil
import subprocess
from pathlib import Path

try:
    from luaparser import ast
except ImportError:  # optional: the friend package runs without it
    ast = None

ROOT = Path(__file__).resolve().parent.parent
# Source archive: third-party cutscene-skip patch, which ships a vanilla fc3_master.
GAME = ROOT / "build/skipfix_src"
TOOLS = ROOT / "tools/dunia2"
WORK = ROOT / "build/puppet_skipfix"
DIST = ROOT / "dist/PuppetProofSkip"
SCRIPT = "domino/user/fc3/fc3_master/fc3_master.fc3_master.lua"

LOAD_ANCHOR = "function export:LuaDependencies()"
CREATE_ANCHOR = "function export:Create(cbox)"
INIT_ANCHOR = "function export:Init(cbox)"
SHUTDOWN_ANCHOR = "function export:ShutDown()"
IN_ANCHOR = "function export:In()"

# Defined at chunk level, before the first vanilla function.
LUA_BLOCK = r'''-- FC3 campaign co-op Lua runtime (Phase 1 native bridge + Phase 0 fallback)
FC3Puppet = FC3Puppet or { errors = {}, peers = {} };

function FC3PuppetNativeBridge()
    if (FC3Puppet.nativeChecked) then
        return FC3Puppet.nativeActive;
    end;
    FC3Puppet.nativeChecked = true;
    local ok, res = pcall(function() return DoConsoleCommand("__coop:ping"); end);
    FC3Puppet.nativeActive = (ok and (res == 2 or res == "ok:v2"));
    return FC3Puppet.nativeActive;
end;

function FC3PuppetLog(msg)
    if (FC3PuppetNativeBridge()) then
        pcall(function() DoConsoleCommand("__coop:log:" .. tostring(msg)); end);
        return;
    end;
    pcall(function()
        local f = io.open("fc3_puppet.log", "a");
        f:write(tostring(msg) .. "\n");
        f:close();
    end);
end;

function FC3PuppetError(err)
    err = tostring(err);
    if (not FC3Puppet.errors[err]) then
        FC3Puppet.errors[err] = true;
        FC3PuppetLog("ERROR " .. err);
    end;
end;

FC3PuppetLog("fc3_master chunk loaded");

function FC3PuppetClearPeers()
    if (FC3Puppet.peers) then
        for slot, p in pairs(FC3Puppet.peers) do
            if (p.entity ~= nil and IsEntityValid(p.entity)) then
                pcall(function() CAPI_Entity.RemoveEntity(p.entity); end);
            end;
        end;
    end;
    FC3Puppet.peers = {};
end;

function export:FC3PuppetStart()
    local mgr = CDominoDelayManager_GetInstance();
    -- In() can run again: drop the old delay so only one ever exists.
    if (FC3Puppet.timer ~= nil) then
        pcall(function() mgr:RemoveDelay(FC3Puppet.timer); end);
    end;
    FC3Puppet.nativeChecked = false;
    FC3Puppet.ticks, FC3Puppet.attempts, FC3Puppet.lastAttempt = 0, 0, nil;
    FC3Puppet.acquired, FC3Puppet.acquireTick, FC3Puppet.acquireFails = false, nil, 0;
    FC3Puppet.target = nil;
    FC3Puppet.unloaded, FC3Puppet.farLogged = 0, false;
    FC3Puppet.peers = FC3Puppet.peers or {};
    FC3Puppet.timer = mgr:CreateDelay(0.05, self, "FC3PuppetTick");
    if (FC3Puppet.timer == nil) then
        FC3PuppetLog("ERROR can't create timer");
        return;
    end;
    mgr:SendCommand(FC3Puppet.timer, "start");
    FC3PuppetLog("timer started (native=" .. tostring(FC3PuppetNativeBridge()) .. ")");
end;

function FC3PuppetStop()
    if (FC3Puppet.timer ~= nil) then
        CDominoDelayManager_GetInstance():RemoveDelay(FC3Puppet.timer);
    end;
    FC3PuppetClearPeers();
    FC3Puppet.timer, FC3Puppet.puppet = nil, nil;
    FC3PuppetLog("ShutDown: timer and remote bodies removed");
end;

function export:FC3PuppetTick()
    local ok, err = pcall(self.FC3PuppetBody, self);
    if (not ok) then
        FC3PuppetError(err);
    end;
    ok, err = pcall(function()
        CDominoDelayManager_GetInstance():SendCommand(FC3Puppet.timer, "restart");
    end);
    if (not ok) then
        FC3PuppetError(err);
    end;
end;

-- Distinct archetypes verified present in base worlds/fc3_main/generated/entitylibrary.fcb
FC3_SLOT_ARCHETYPES = {
    [0] = "FC3_NPC:Companions/BaseCompanion_FC3.SAM_015_Sam",
    [1] = "FC3_NPC:Companions/BaseCompanion_FC3.WIL_050_Olivier",
    [2] = "FC3_NPC:Merc/BaseMerc_FC3.Rebel_Assaulter.Rebel_Assaulter_Allied",
    [3] = "FC3_NPC:Villagers/BaseVillager_FC3.Villager_Poor_Male",
};

function FC3PuppetSyncNativePeers(player, px, py, pz)
    local s = FC3Puppet;
    local conn, localSlot, peerCount, tetherRadius = DoConsoleCommand("__coop:info");
    tetherRadius = tetherRadius or 110;
    local maxDistSq = tetherRadius * tetherRadius;

    -- F9 Teleport-to-Host handler (solves solo streaming distance gap on guests)
    local wantTether, hx, hy, hz = DoConsoleCommand("__coop:pop_tether");
    if (wantTether and hx and hy and hz) then
        local dest = luavec and luavec.new(hx + 1.5, hy, hz + 0.25) or { hx + 1.5, hy, hz + 0.25 };
        local okTel = pcall(function() CAPI_Entity.TeleportEntityPos(player, dest, true); end);
        if (not okTel) then
            pcall(function() CAPI_Entity.SetEntityPositionVec3(player, dest); end);
        end;
        px, py, pz = hx + 1.5, hy, hz + 0.25;
        FC3PuppetLog("F9 teleported local player to host at " .. hx .. " " .. hy .. " " .. hz);
    end;

    for slot = 0, 3 do
        local active, x, y, z, rx, ry, rz = DoConsoleCommand("__coop:peer:" .. slot);
        local p = s.peers[slot];
        if (not active) then
            if (p and p.entity ~= nil) then
                if (IsEntityValid(p.entity)) then
                    pcall(function() CAPI_Entity.RemoveEntity(p.entity); end);
                end;
                s.peers[slot] = nil;
                FC3PuppetLog("removed disconnected peer slot " .. slot);
            end;
        else
            if (p == nil) then
                p = { attempts = 0, lastAttempt = nil, acquired = false, acquireTick = nil, unloaded = 0 };
                s.peers[slot] = p;
            end;
            local distSq = (x - px) ^ 2 + (y - py) ^ 2 + (z - pz) ^ 2;
            if (distSq <= maxDistSq) then
                if (p.entity == nil or not IsEntityValid(p.entity)) then
                    local wait = p.attempts < 10 and 40 or 200;
                    if (p.lastAttempt == nil or s.ticks - p.lastAttempt >= wait) then
                        local arch = FC3_SLOT_ARCHETYPES[slot] or FC3_SLOT_ARCHETYPES[3];
                        if (p.attempts % 3 == 2) then
                            arch = FC3_SLOT_ARCHETYPES[3];
                        end;
                        p.attempts = p.attempts + 1;
                        p.lastAttempt = s.ticks;
                        p.acquired, p.acquireTick, p.unloaded = false, nil, 0;
                        p.entity = SpawnEntityFromArchetype(arch, x, y, z, rx or 0, ry or 0, rz or 0);
                        FC3PuppetLog("slot " .. slot .. " spawn #" .. p.attempts .. " " .. arch .. " -> " .. tostring(p.entity));
                    end;
                end;

                local ent = p.entity;
                local valid = ent ~= nil and IsEntityValid(ent);
                local loaded = valid and CAPI_Entity.IsEntityLoaded(ent);
                if (loaded) then
                    p.unloaded = 0;
                    if (not p.acquired and (p.acquireTick == nil or s.ticks - p.acquireTick >= 40)) then
                        p.acquireTick = s.ticks;
                        local ok, res = pcall(function() return CAPI_AI.AcquireControl(ent, true); end);
                        p.acquired = ok and res == true;
                        if (p.acquired) then
                            pcall(function() CAPI_Pawn.ShutdownGOSM(ent); end);
                            FC3PuppetLog("slot " .. slot .. " AcquireControl+ShutdownGOSM ok");
                        end;
                    end;
                    local posVec = luavec and luavec.new(x, y, z) or { x, y, z };
                    local angVec = luavec and luavec.new(rx or 0, ry or 0, rz or 0) or { rx or 0, ry or 0, rz or 0 };
                    CAPI_Entity.SetEntityPositionVec3(ent, posVec);
                    CAPI_Entity.SetEntityAngles(ent, angVec);
                elseif (ent ~= nil) then
                    p.unloaded = p.unloaded + 1;
                    if (p.unloaded >= 100) then
                        if (valid) then CAPI_Entity.RemoveEntity(ent); end;
                        p.entity, p.unloaded = nil, 0;
                    end;
                end;
            end;
        end;
    end;
end;

-- Target from fc3_puppet_pos.txt, or nil. The helper creates it only after the user presses Enter.
function FC3PuppetTarget()
    local s = FC3Puppet;
    local f = io.open("fc3_puppet_pos.txt", "r");
    if (f == nil) then
        s.target = nil;
        return nil;
    end;
    local line = f:read("*a");
    f:close();
    -- The newline is required: without it the last number may be cut short.
    local a, b, c = string.match(line or "", "^(%S+) (%S+) (%S+)\r?\n$");
    a, b, c = tonumber(a), tonumber(b), tonumber(c);
    local function finite(n) return n ~= nil and n == n and n > -1e9 and n < 1e9; end;
    if (finite(a) and finite(b) and finite(c)) then
        s.target = { a, b, c };
    end;
    return s.target;
end;

function export:FC3PuppetBody()
    local s = FC3Puppet;
    s.ticks = s.ticks + 1;
    -- Before the player check, so a dead timer and a missing player look different in the log.
    if (s.ticks == 1 or s.ticks % 100 == 0) then
        FC3PuppetLog("heartbeat tick " .. s.ticks);
    end;

    local player = GetLocalPlayerId();
    if (player == nil or player == GetInvalidEntityId() or not CAPI_Entity.IsEntityLoaded(player)) then
        return;
    end;
    local px = CAPI_Entity.GetEntityPosition(player, 0);
    local py = CAPI_Entity.GetEntityPosition(player, 1);
    local pz = CAPI_Entity.GetEntityPosition(player, 2);

    -- Phase 1 native bridge path: zero file I/O, up to 4 players, full 3D position + facing angles
    if (FC3PuppetNativeBridge()) then
        FC3PuppetSyncNativePeers(player, px, py, pz);
        return;
    end;

    pcall(function()
        local f = io.open("fc3_player_pos.txt", "w");
        f:write(px .. " " .. py .. " " .. pz .. "\n");
        f:close();
    end);

    -- Human gate: without a target make no spawn, AcquireControl, move or remove call (loading is unsafe).
    local target = FC3PuppetTarget();
    if (target == nil) then
        s.unloaded = 0;
        if (s.ticks % 50 == 1) then
            FC3PuppetLog("tick " .. s.ticks .. " player " .. px .. " " .. py .. " " .. pz .. " waiting for target");
        end;
        return;
    end;

    if (s.puppet == nil or not IsEntityValid(s.puppet)) then
        -- 0.1 s ticks: 10 attempts 2 s apart, then one every 10 s
        local wait = s.attempts < 10 and 20 or 100;
        if (s.lastAttempt == nil or s.ticks - s.lastAttempt >= wait) then
            local archetypes = {
                "FC3_NPC:Villagers/BaseVillager_FC3.Villager_Poor_Male",
                "FC3_NPC:Villagers/UniqueVillager_FC3.Rebel_Guard",
            };
            local archetype = archetypes[s.attempts % 2 + 1];
            s.attempts = s.attempts + 1;
            s.lastAttempt = s.ticks;
            s.acquired, s.acquireTick, s.acquireFails = false, nil, 0;
            s.unloaded = 0;
            s.puppet = SpawnEntityFromArchetype(archetype, px + 2, py, pz, 0, 0, 0);
            local valid = s.puppet ~= nil and IsEntityValid(s.puppet);
            FC3PuppetLog("spawn attempt " .. s.attempts .. " " .. archetype .. " returned " .. tostring(s.puppet) .. " valid " .. tostring(valid));
        end;
    end;

    local puppet = s.puppet;
    local valid = puppet ~= nil and IsEntityValid(puppet);
    local loaded = valid and CAPI_Entity.IsEntityLoaded(puppet);

    -- AcquireControl only succeeds on an idle pawn, so retry every 2 s until it does.
    if (loaded and not s.acquired and (s.acquireTick == nil or s.ticks - s.acquireTick >= 20)) then
        s.acquireTick = s.ticks;
        local ok, result = pcall(function() return CAPI_AI.AcquireControl(puppet, true); end);
        s.acquired = ok and result == true;
        if (not s.acquired) then
            s.acquireFails = s.acquireFails + 1;
        end;
        if (s.acquired or s.acquireFails <= 5) then
            FC3PuppetLog("AcquireControl ok " .. tostring(ok) .. " result " .. tostring(result));
        end;
    end;

    -- Logged before this tick's move, so it shows whether the previous move stuck.
    if (s.ticks % 50 == 1) then
        local msg = "tick " .. s.ticks .. " player " .. px .. " " .. py .. " " .. pz;
        if (valid) then
            msg = msg .. " puppet " .. tostring(CAPI_Entity.GetEntityPosition(puppet, 0))
                .. " " .. tostring(CAPI_Entity.GetEntityPosition(puppet, 1))
                .. " " .. tostring(CAPI_Entity.GetEntityPosition(puppet, 2));
        end;
        FC3PuppetLog(msg .. " loaded " .. tostring(loaded));
    end;

    if (not loaded) then
        -- Streamed out or never loaded: after 5 s drop it so the spawn path makes a new one.
        if (puppet ~= nil) then
            s.unloaded = s.unloaded + 1;
            if (s.unloaded >= 50) then
                if (valid) then
                    CAPI_Entity.RemoveEntity(puppet);
                end;
                s.puppet, s.unloaded = nil, 0;
                FC3PuppetLog("removed puppet: not loaded for 5 s");
            end;
        end;
        return;
    end;
    s.unloaded = 0;

    local x, y, z = target[1], target[2], target[3];
    -- A far target would stream the puppet out, so leave it where it is.
    if ((x - px) ^ 2 + (y - py) ^ 2 + (z - pz) ^ 2 > 100 ^ 2) then
        if (not s.farLogged) then
            s.farLogged = true;
            FC3PuppetLog("target over 100 m from player, not moving: " .. x .. " " .. y .. " " .. z);
        end;
        return;
    end;
    -- luavec (LuaLibMath) is a plain {x,y,z} table; that library may not be loaded here.
    CAPI_Entity.SetEntityPositionVec3(puppet, luavec and luavec.new(x, y, z) or { x, y, z });
end;

'''

def guarded(call: str) -> str:
    return f"""
    local fc3pOk, fc3pErr = pcall(function() {call}; end);
    if (not fc3pOk) then
        FC3PuppetError(fc3pErr);
    end;"""


# Init is a second start point in case a save load never calls In(); Start never stacks timers.
HOOKS = {
    CREATE_ANCHOR: '\n    FC3PuppetLog("Create called");',
    INIT_ANCHOR: '\n    FC3PuppetLog("Init called");' + guarded("self:FC3PuppetStart()"),
    SHUTDOWN_ANCHOR: guarded("FC3PuppetStop()"),
    IN_ANCHOR: '\n    FC3PuppetLog("In called");' + guarded("self:FC3PuppetStart()"),
}


def patch(src: str) -> str:
    for anchor in (LOAD_ANCHOR, *HOOKS):
        assert src.count(anchor) == 1, f"anchor {anchor!r} found {src.count(anchor)} times"
    assert "FC3Puppet" not in src, "source is already patched"
    eol = "\r\n" if "\r\n" in src else "\n"
    for anchor, hook in HOOKS.items():
        src = src.replace(anchor, anchor + hook.replace("\n", eol))
    # Last, because the block itself mentions export methods.
    src = src.replace(LOAD_ANCHOR, LUA_BLOCK.replace("\n", eol) + LOAD_ANCHOR)
    if ast:
        ast.parse(src)
    return src


def run(exe: Path, *args) -> None:
    # The tool caches an absolute list path here and crashes once the folder has moved; it recreates it.
    (exe.parent / "projects/Far Cry 3.json").unlink(missing_ok=True)
    subprocess.run([str(exe), *map(str, args)], check=True)


def count(folder: Path) -> int:
    return sum(p.is_file() for p in folder.rglob("*"))


def main(game: Path = GAME, work: Path = WORK, dist: Path = DIST, tools: Path = TOOLS) -> None:
    # Same rule as build.ps1: once a mod is installed, the vanilla archive is the launcher's backup.
    fat = game / "_fc3_coop_backup/files/data_win32/patch.fat"
    if not fat.is_file():
        fat = game / "data_win32/patch.fat"
    unpacked, verify = work / "unpacked", work / "verify"
    for folder in (unpacked, verify, dist):
        if folder.exists():
            shutil.rmtree(folder)

    run(tools / "Gibbed.Dunia2.Unpack.exe", "-o", fat, unpacked)
    script = unpacked / SCRIPT
    shutil.copyfile(script, work / "fc3_master.vanilla.lua")
    # latin-1 + bytes keeps every untouched byte identical
    patched = patch(script.read_bytes().decode("latin-1")).encode("latin-1")
    script.write_bytes(patched)

    out_fat = dist / "data_win32/patch.fat"
    out_fat.parent.mkdir(parents=True)
    run(tools / "Gibbed.Dunia2.Pack.exe", out_fat, unpacked)
    run(tools / "Gibbed.Dunia2.Unpack.exe", "-o", out_fat, verify)

    assert (verify / SCRIPT).read_bytes() == patched, "patched script differs after round trip"
    assert count(verify) == count(unpacked), f"entry count {count(verify)} != {count(unpacked)}"
    shipped = sorted(p.relative_to(dist).as_posix() for p in dist.rglob("*") if p.is_file())
    assert shipped == ["data_win32/patch.dat", "data_win32/patch.fat"], shipped
    print(f"OK source {fat}\nOK {count(verify)} entries verified, built {dist}")


if __name__ == "__main__":
    main()
