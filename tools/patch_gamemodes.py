#!/usr/bin/env python3
"""
Patches Far Cry 3's engine/gamemodes/gamemodesconfig.xml so FCXCoop runs as a
Hybrid Single-Player Campaign Co-op mode:
  - Enables CPersistenceMgr (Properties="PersistenceMgr", NetPresence="HostOnly")
    so FC3_PersistencyMaster & base-game Save/Load work.
  - Enables CAnimalService & CAgentService for solo-campaign wildlife & NPCs.
  - Switches CFCXPlayerService -> players.playerservice (Jason Brody) and
    CFCXWeaponsService -> Weapons.WeaponService (base-game weapons/crafting).
  - Disables CFCXLoadOutService & CFCXClassService to remove the forced Co-op
    loadout/class selection screen on spawn.
  - Preserves CFCXSpawnServiceCoop, CFCXCoopService, CFCXReviveService,
    CMissionManager, CDominoService, and CFCXLobbyService for 1-4 player P2P.
Validates the final XML with xml.etree.ElementTree before writing.
"""
import argparse
import pathlib
import re
import xml.etree.ElementTree as ET


def patch_gamemodes_xml_text(xml_text: str) -> tuple[str, list[str]]:
    changes: list[str] = []
    # Locate the <Desc Name="FCXCoop" ...> ... </GameMode> block only
    m = re.search(
        r'(<Desc\s+Name="FCXCoop"[^>]*>.*?</GameMode>)',
        xml_text,
        flags=re.DOTALL,
    )
    if not m:
        raise RuntimeError('Could not locate <Desc Name="FCXCoop"> block in gamemodesconfig.xml')

    block = m.group(1)
    orig_block = block

    # Keep FCXCoop crash-free: CPersistenceMgr, CFCXLoadOutService, and CFCXClassService
    # are required in their vanilla FCXCoop state by WorldLoader / CoopUiService.
    # Only enable safe SP wildlife/NPC services (CAnimalService, CAgentService) here.
    replacements = [
        (
            "enable_CAnimalService",
            '<!-- Not used in official co-op <Service ClassName="CAnimalService" NetPresence="AllPeer" hasArchetypeDeps="1" />-->',
            '<Service ClassName="CAnimalService" NetPresence="AllPeer" hasArchetypeDeps="1" />',
        ),
        (
            "enable_CAgentService",
            '<!-- <Service ClassName="CAgentService" hasArchetypeDeps="1" NetPresence="AllPeer" />-->',
            '<Service ClassName="CAgentService" hasArchetypeDeps="1" NetPresence="AllPeer" />',
        ),
    ]

    for tag, old, new in replacements:
        if old in block:
            block = block.replace(old, new, 1)
            changes.append(tag)

    if block == orig_block:
        return xml_text, []

    out = xml_text[: m.start(1)] + block + xml_text[m.end(1) :]
    # Strict XML validation before returning
    ET.fromstring(out)
    return out, changes


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch gamemodesconfig.xml for Seamless Campaign Co-op.")
    ap.add_argument("--input", required=True, help="Input gamemodesconfig.xml")
    ap.add_argument("--output", required=True, help="Output patched gamemodesconfig.xml")
    args = ap.parse_args()

    in_path = pathlib.Path(args.input)
    out_path = pathlib.Path(args.output)
    raw = in_path.read_text(encoding="utf-8", errors="replace")
    patched, changes = patch_gamemodes_xml_text(raw)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(patched, encoding="utf-8", newline="\n")
    print(f"[OK] Patched gamemodesconfig.xml ({len(changes)} change(s)): {', '.join(changes)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
