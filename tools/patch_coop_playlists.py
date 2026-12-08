#!/usr/bin/env python3
"""
Patches Far Cry 3's generated\\nomadobjecttemplates.fcb (from common.fat) via FCBConverter
so Co-op playlists (Private Coop, Local Coop, Public Coop) allow starting solo (minPlayersInRound=1),
support up to 4 players (maxPlayersInRound=4), and use a fast 5s countdown.
"""
import argparse
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
FCB_EXE = REPO_ROOT / "tools" / "fcbconverter" / "FCBConverter" / "FCBConverter.exe"

PLAYLIST_NAME_RE = re.compile(r'name="name"\s+value-String="([^"]+)"')
INT32_FIELD_RE = re.compile(
    r'(name="(?P<field>[^"]+)"\s+value-Int32=")(?P<val>-?\d+)("\s+type="BinHex">)(?P<hex>[0-9A-Fa-f]+)(<)'
)


def run_fcbconverter(src_path: pathlib.Path) -> None:
    if not FCB_EXE.is_file():
        raise FileNotFoundError(f"FCBConverter.exe not found at {FCB_EXE}")
    env = os.environ.copy()
    env["DOTNET_ROLL_FORWARD"] = "Major"
    res = subprocess.run(
        [str(FCB_EXE), f"-source={src_path}"],
        cwd=str(FCB_EXE.parent),
        env=env,
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        raise RuntimeError(
            f"FCBConverter failed on {src_path} (exit {res.returncode}):\n{res.stdout}\n{res.stderr}"
        )


def _str_to_binhex(s: str) -> str:
    return (s.encode("ascii") + b"\x00").hex().upper()


def patch_playlist_xml_text(
    xml_text: str,
    target_substrings: tuple[str, ...] = ("coop",),
    redirect_vidar_to_fc3_main: bool = True,
) -> tuple[str, list[dict]]:
    """Patch Int32 fields for Co-op playlists and optionally redirect coop_vidar -> fc3_main."""
    lines = xml_text.splitlines()
    edits_wanted = {
        "minPlayersInRound": 1,
        "maxPlayersInRound": 4,
        "matchCountdownInSecs": 5,
    }
    changes: list[dict] = []

    for idx, line in enumerate(lines):
        m = PLAYLIST_NAME_RE.search(line)
        if not m:
            continue
        pl_name = m.group(1)
        if not any(sub in pl_name.lower() for sub in target_substrings):
            continue

        pl_change = {"playlist": pl_name, "line": idx + 1, "fields": {}}
        done = set()
        # Playlist fields appear within the next ~60 lines of the same <object>
        for j in range(idx, min(idx + 60, len(lines))):
            if j > idx and "</object>" in lines[j]:
                break
            fm = INT32_FIELD_RE.search(lines[j])
            if not fm:
                continue
            field = fm.group("field")
            if field in edits_wanted and field not in done:
                old_val = int(fm.group("val"))
                new_val = edits_wanted[field]
                new_hex = struct.pack("<i", new_val).hex().upper()
                lines[j] = INT32_FIELD_RE.sub(
                    lambda mm: f"{mm.group(1)}{new_val}{mm.group(4)}{new_hex}{mm.group(6)}",
                    lines[j],
                    count=1,
                )
                pl_change["fields"][field] = {"old": old_val, "new": new_val}
                done.add(field)
        if pl_change["fields"]:
            changes.append(pl_change)

    # Only redirect coop_huginn -> fc3_main if fc3_main is NOT already present as a Map in this FCB
    already_has_fc3_main = any('name="sName" value-String="fc3_main"' in l for l in lines)
    if redirect_vidar_to_fc3_main and not already_has_fc3_main:
        fc3_hex = _str_to_binhex("fc3_main")
        target_map = "coop_huginn"  # Chapter 1 ("Ready or Not")
        map_defs_patched = 0
        supported_refs_patched = 0
        for idx, line in enumerate(lines):
            # Map definition block: sName="coop_freyja" followed by sBfName="multicommon"
            if f'name="sName" value-String="{target_map}"' in line:
                lines[idx] = re.sub(
                    rf'value-String="{target_map}" type="BinHex">[0-9A-Fa-f]+<',
                    f'value-String="fc3_main" type="BinHex">{fc3_hex}<',
                    line,
                )
                if idx + 1 < len(lines) and 'name="sBfName" value-String="multicommon"' in lines[idx + 1]:
                    lines[idx + 1] = re.sub(
                        r'value-String="multicommon" type="BinHex">[0-9A-Fa-f]+<',
                        f'value-String="fc3_main" type="BinHex">{fc3_hex}<',
                        lines[idx + 1],
                    )
                map_defs_patched += 1
            elif f'name="Map" value-String="{target_map}"' in line:
                lines[idx] = re.sub(
                    rf'value-String="{target_map}" type="BinHex">[0-9A-Fa-f]+<',
                    f'value-String="fc3_main" type="BinHex">{fc3_hex}<',
                    line,
                )
                supported_refs_patched += 1
        if map_defs_patched or supported_refs_patched:
            changes.append({
                "playlist": f"MapRedirect({target_map}->fc3_main)",
                "line": 0,
                "fields": {
                    "map_defs_redirected": map_defs_patched,
                    "supported_map_refs_redirected": supported_refs_patched,
                },
            })

    return "\n".join(lines) + "\n", changes


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch Far Cry 3 Co-op playlists for solo-start (1-4 players).")
    ap.add_argument("--input-fcb", required=True, help="Path to vanilla generated/nomadobjecttemplates.fcb")
    ap.add_argument("--out-fcb", required=True, help="Output path for patched nomadobjecttemplates.fcb")
    ap.add_argument("--work-dir", default=str(REPO_ROOT / "build" / "fcb_work"), help="Temporary FCB conversion dir")
    ap.add_argument("--report", default=str(REPO_ROOT / "build" / "playlist_patch_report.json"), help="JSON report path")
    args = ap.parse_args()

    in_fcb = pathlib.Path(args.input_fcb)
    out_fcb = pathlib.Path(args.out_fcb)
    work_dir = pathlib.Path(args.work_dir)
    if not in_fcb.is_file():
        raise FileNotFoundError(f"Input FCB not found: {in_fcb}")

    if work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)

    staged_fcb = work_dir / "nomadobjecttemplates.fcb"
    shutil.copy2(in_fcb, staged_fcb)

    print(f"[1/3] Converting {staged_fcb.name} -> XML via FCBConverter...")
    run_fcbconverter(staged_fcb)
    xml_path = work_dir / "nomadobjecttemplates.converted.xml"
    if not xml_path.is_file():
        # FCBConverter may name output <stem>.xml depending on version
        cands = list(work_dir.glob("*.xml"))
        if not cands:
            raise FileNotFoundError(f"FCBConverter produced no XML in {work_dir}")
        xml_path = cands[0]

    print(f"[2/3] Patching Co-op playlists in {xml_path.name}...")
    raw_xml = xml_path.read_text(encoding="utf-8", errors="replace")
    patched_xml, changes = patch_playlist_xml_text(raw_xml)
    if not changes:
        raise RuntimeError("No Co-op playlists found to patch in nomadobjecttemplates XML!")
    xml_path.write_text(patched_xml, encoding="utf-8", newline="\n")

    print(f"[3/3] Recompiling {xml_path.name} -> FCB via FCBConverter...")
    staged_fcb.unlink(missing_ok=True)
    run_fcbconverter(xml_path)
    rebuilt_cands = [p for p in work_dir.glob("*.fcb") if p.is_file()]
    if not rebuilt_cands:
        raise FileNotFoundError(f"FCBConverter produced no rebuilt .fcb in {work_dir}")
    rebuilt_fcb = rebuilt_cands[0]

    out_fcb.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(rebuilt_fcb, out_fcb)

    report = {
        "input_fcb": str(in_fcb),
        "output_fcb": str(out_fcb),
        "output_size": out_fcb.stat().st_size,
        "patched_playlists": changes,
    }
    report_path = pathlib.Path(args.report)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    print(f"[OK] Patched {len(changes)} Co-op playlist(s) -> {out_fcb} ({out_fcb.stat().st_size:,} bytes)")
    for c in changes:
        print(f"     - {c['playlist']}: {c['fields']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
