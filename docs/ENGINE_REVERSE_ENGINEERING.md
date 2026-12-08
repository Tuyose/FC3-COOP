# Far Cry 3 Patch 1.06 — Verified Engine Reverse Engineering & Live Lua API Reference

All signatures, argument orders, and event names below were verified directly against `FC3.dll` (DX9, `40,720,424` bytes), `FC3_d3d11.dll` (DX11, `40,869,416` bytes), and unpacked `work/fc3_main/domino/system/` Lua scripts.

---

## 1. Verified Native RVAs (`FC3.dll` & `FC3_d3d11.dll`, Patch 1.06)
Verified automatically by `tests/test_engine_signatures.py`:
- `CTimer::Update`: DX9 `0x01627A00`, DX11 `0x01638970` (`this` in `ESI`)
- `Lua_DoConsoleCommand`: DX9 `0x00657820`, DX11 `0x0065EA10` (`__cdecl(lua_State* L)`)
- `Native_GetLocalPlayerId`: DX9 `0x00C79CB0`, DX11 `0x00C80190`
- `Native_GetEntityPos`: DX9 `0x00657B80`, DX11 `0x0065ED70`
- `Native_GetEntityAngles`: DX9 `0x017C1680`, DX11 `0x017D22C0` (`id_ptr` in `EAX`, `out` in `EDI`)
- `lua_pushstring`: DX9 `0x016168A0`, DX11 `0x01627800` (`L` in `ESI`)
- `g_pLuaMgr`: DX9 `0x02804B50`, DX11 `0x02829C48` (`lua_State*` at `*g_pLuaMgr + 0x04`)
- `luaD_protectedparser`, `lua_getS`, `luaD_pcall`, `lua_f_call`: verified on both DX9 & DX11.
- **Dunia 2 Lua 5.1 `TValue` layout:** 8 bytes (`{ union { void* gc; float n; int b; } v; int tt; }`), `LUA_TBOOLEAN=1`, `LUA_TNUMBER=3`, `LUA_TSTRING=4`, `LUA_TFUNCTION=6`. `sizeof(TString) == 0x10`.
- **Zero-recompile direct closure call:** Caching `base[1]` (`LClosure*` + `tt=6`) from `DoConsoleCommand("__coop:register_tick", FC3Coop_Tick)` allows calling `FC3Coop_Tick` directly via `luaD_pcall` with zero parsing, zero compilation, and zero GC allocations per tick.

---

## 2. Verified Live `fc3_main` Lua APIs (From Unpacked Domino System Boxes)

### 2.1 Combat & Health (`work/fc3_main/domino/system/healthmodifier.lua`)
Exact 3-argument order (**entity, origin, value**):
- `CAPI_Pawn.DamagePawn(entity, origin, value)`
- `CAPI_Pawn.HealPawn(entity, origin, value)`
- `CAPI_Pawn.SetPawnHealth(entity, origin, value)`

### 2.2 Live Combat, Weapon & World-Progress Events (`pawnkilllistener.lua`, `pawnweaponfiredlistener.lua`, `radiotowerlistener.lua`, `collectiblelistener.lua`)
Registered via `CEntityGroupManager_GetInstance():RegisterScriptEvent(groupOrEntity, eventName, handlerTable, callbackName)`:
- `"Die"` -> `handler:OnDie(event, instigator, reason, victim, emitterName)`
- `"CFCXWeaponShootEvent"` -> `handler:OnShoot(event, wielder, name, class, ammo)`

Registered via `CScriptCallbackSystem_GetInstance():RegisterEventCallback(player, handlerTable, callbackName, eventName)`:
- `"CRadioTowerFinishedEvent"` -> `handler:OnTower(radioPanelId)`
- `"CCollectibleCollectedEvent"` -> `handler:OnCollect(collectibleId)`

### 2.3 Army Allegiance & Invincibility (`pawnsetarmy.lua`, `pawnrelationshipmodifier.lua`, `pawninvinciblestate.lua`)
- `CAPI_NPC.SwitchArmy(entity, armyId)` — `0 = Blue (Player/Rakyat)`, `1 = Red (Pirates)`, `2 = Grey`, `3 = Neutral`, `4 = Green`
- `CAPI_NPC.SetAlliedWithArmyMask(entity, mask)` / `SetHostileWithArmyMask(entity, mask)` — bitmask: `1 = Blue`, `2 = Red`, `4 = Grey`, `8 = Neutral`, `16 = Green`, `32 = Yellow`
- `SendRegisteredEventToEntity(entity, "CFCXCountersComponent_SetInvincible", {})` / `"CFCXCountersComponent_UnsetInvincible"`

### 2.4 Mission Layer Control (`missionblocklayer.lua`, `getmissionlayerstate.lua`)
- `CMissionManager.GetInstance():SetMBlockLayerStateById(missionBlockId, missionLayerId, state)` — `0 = Disable`, `2 = Activate`, `3 = Deactivate`
- `CMissionManager.GetInstance():GetMBlockLayerStateByName(missionName, layerName)`

### 2.5 Animation & Vehicles (`pmsvaluesmodifier_v2.lua`, `agentlocomotionmodifier.lua`, `vehicleuse.lua`)
- `CAPI_Pawn.SetPawnStance(entity, stance)` / `GetPawnStance(entity)`
- `CAPI_Pawn.SetPMSValueFloat(entity, pmsName, value)` / `SetPMSValueBool` / `SetPMSValueEnum`
- `SetLocomotionType(groupOrEntity, locoType)` — `0 = Default`, `1 = Limp`, `2 = Panic`
- `CAPI_Pawn.GetPawnVehicle(entity)` / `GetPawnVehicleSeat(entity)` / `GetPawnVehicleType(entity)`
- `CAPI_Vehicle.VehicleUseTakeSeat(...)` / `VehicleUseExit(...)`

### 2.6 Native HUD Toast (`diplaytextmodifier.lua`)
- `CFCXHudDisplayHelper.GetInstance():CreateText(timer, priority, slotId, ...)` / `DisplayText(id)` / `DeleteText(id)`
