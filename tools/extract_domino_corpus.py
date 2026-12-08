#!/usr/bin/env python3
"""
Unpacks Far Cry 3 Dunia 2 archives (patch.fat, fc3_main.fat, optionally multicommon.fat)
and builds a structured index of all Domino Lua mission/world scripts in work/domino_index.json.
"""
import argparse
import collections
import json
import os
import pathlib
import re
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
UNPACK_EXE = REPO_ROOT / "tools" / "dunia2" / "Gibbed.Dunia2.Unpack.exe"

DOMINO_HEADER_RE = re.compile(r"Domino auto-generated LUA script", re.IGNORECASE)
BOX_PATH_RE = re.compile(r"""["'](domino/[^"']+|Domino/[^"']+)["']""")
EXPORT_CLASS_RE = re.compile(r"export\.([A-Za-z0-9_]+)\s*=\s*")
SOURCE_DOC_RE = re.compile(r"domino/(?:user|library)/[A-Za-z0-9_/\.-]+", re.IGNORECASE)


def categorize_doc(doc_path: str) -> str:
    low = doc_path.lower()
    if "fc3_mainmissions" in low:
        return "main_mission"
    if "fc3_outpost" in low:
        return "outpost"
    if "fc3_master" in low:
        return "master"
    if "fc3_persistency" in low:
        return "persistency"
    if "fc3_poisquests" in low or "quest" in low:
        return "side_quest"
    if "/coop/" in low:
        return "coop_official"
    if "/library/" in low:
        return "library"
    return "other"


def unpack_archive(fat_path: pathlib.Path, out_dir: pathlib.Path, force: bool = False) -> None:
    marker = out_dir / ".unpacked_ok"
    if marker.exists() and not force:
        print(f"[SKIP] Already unpacked: {out_dir}")
        return
    if not fat_path.exists():
        raise FileNotFoundError(f"Archive not found: {fat_path}")
    out_dir.mkdir(parents=True, exist_ok=True)
    print(f"[UNPACK] {fat_path} -> {out_dir} ...")
    cmd = [str(UNPACK_EXE), "--overwrite", str(fat_path), str(out_dir)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout[-2000:])
        print(res.stderr[-2000:], file=sys.stderr)
        raise RuntimeError(f"Gibbed.Dunia2.Unpack failed on {fat_path} (exit {res.returncode})")
    marker.write_text("ok\n", encoding="utf-8")
    print(f"[OK] Unpacked {fat_path.name}")


def index_lua_tree(archive_name: str, root_dir: pathlib.Path) -> tuple[list[dict], collections.Counter]:
    entries = []
    box_counts: collections.Counter = collections.Counter()
    if not root_dir.exists():
        return entries, box_counts

    lua_files = list(root_dir.rglob("*.lua"))
    print(f"[INDEX] Scanning {len(lua_files)} .lua files in {archive_name}...")
    for lua_path in lua_files:
        try:
            text = lua_path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        is_domino = bool(DOMINO_HEADER_RE.search(text[:512]))
        boxes = sorted(set(BOX_PATH_RE.findall(text)))
        for b in boxes:
            box_counts[b] += 1

        # Identify source document path from comments or require/CreateBox strings
        doc_matches = SOURCE_DOC_RE.findall(text[:2048])
        source_doc = doc_matches[0] if doc_matches else ""
        if not source_doc:
            m = EXPORT_CLASS_RE.search(text[:2048])
            source_doc = m.group(1) if m else lua_path.stem

        sp_flags = {
            "uses_get_local_player": any("GetLocalPlayer" in b for b in boxes) or ("GetLocalPlayer" in text),
            "uses_narrative_or_cutscene": any(("Narrative/" in b or "Cinematic" in b or "PlaySequence" in b or "Cutscene" in b) for b in boxes),
            "uses_mission_controller": any("MissionController" in b for b in boxes),
            "uses_proximity_or_trigger": any(("ProximityMonitor" in b or "TriggerMonitor" in b) for b in boxes),
            "uses_vehicle_or_pawn_switch": any(("ForceInVehicle" in b or "SwitchPawnPlayer" in b) for b in boxes),
            "uses_coop_boxes": any("Domino/System/Coop/" in b for b in boxes),
        }

        entries.append({
            "archive": archive_name,
            "rel_path": str(lua_path.relative_to(root_dir)).replace("\\", "/"),
            "size": lua_path.stat().st_size,
            "is_domino": is_domino,
            "source_doc": source_doc,
            "category": categorize_doc(source_doc),
            "box_count": len(boxes),
            "boxes": boxes,
            "flags": sp_flags,
        })
    return entries, box_counts


def main() -> int:
    ap = argparse.ArgumentParser(description="Unpack and index Far Cry 3 Domino Lua scripts.")
    ap.add_argument("--game-dir", required=True, help="Path to Far Cry 3 install directory")
    ap.add_argument("--work-dir", default=str(REPO_ROOT / "work"), help="Scratch directory for unpacked files")
    ap.add_argument("--include-fc3-main", action="store_true", help="Unpack worlds/fc3_main/fc3_main.fat (3.5 GB)")
    ap.add_argument("--include-multicommon", action="store_true", help="Unpack worlds/multicommon/multicommon.fat (2.6 GB)")
    ap.add_argument("--force", action="store_true", help="Re-unpack even if already extracted")
    args = ap.parse_args()

    game_dir = pathlib.Path(args.game_dir)
    work_dir = pathlib.Path(args.work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)

    # Always unpack vanilla patch.fat (prefer backup if mod already installed)
    backup_patch = game_dir / "_fc3_coop_backup" / "data_win32" / "patch.fat"
    patch_fat = backup_patch if backup_patch.exists() else (game_dir / "data_win32" / "patch.fat")
    unpack_archive(patch_fat, work_dir / "patch", force=args.force)

    if args.include_fc3_main:
        unpack_archive(game_dir / "data_win32" / "worlds" / "fc3_main" / "fc3_main.fat", work_dir / "fc3_main", force=args.force)

    if args.include_multicommon:
        unpack_archive(game_dir / "data_win32" / "worlds" / "multicommon" / "multicommon.fat", work_dir / "multicommon", force=args.force)

    all_entries = []
    total_boxes: collections.Counter = collections.Counter()
    for name in ("patch", "fc3_main", "multicommon"):
        e, b = index_lua_tree(name, work_dir / name)
        all_entries.extend(e)
        total_boxes.update(b)

    cat_counts = collections.Counter(e["category"] for e in all_entries)
    flag_counts = collections.Counter()
    for e in all_entries:
        for k, v in e["flags"].items():
            if v:
                flag_counts[k] += 1

    out_path = work_dir / "domino_index.json"
    summary = {
        "total_lua_files": len(all_entries),
        "domino_files": sum(1 for e in all_entries if e["is_domino"]),
        "categories": dict(cat_counts),
        "flags": dict(flag_counts),
        "top_boxes": total_boxes.most_common(40),
        "entries": all_entries,
    }
    out_path.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"\n[OK] Wrote {out_path}")
    print(f"     Total Lua files : {summary['total_lua_files']} (Domino: {summary['domino_files']})")
    print(f"     Categories      : {dict(cat_counts)}")
    print(f"     SP Flags        : {dict(flag_counts)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
