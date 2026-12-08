#!/usr/bin/env python3
"""
Verifies that our compiled native dinput8.dll proxy is 32-bit x86 (i386)
and exports the exact 6 standard DirectInput8 functions at ordinals 1..6.
"""
import pathlib
import sys
import pefile

EXPECTED_EXPORTS = {
    1: b"DirectInput8Create",
    2: b"DllCanUnloadNow",
    3: b"DllGetClassObject",
    4: b"DllRegisterServer",
    5: b"DllUnregisterServer",
    6: b"GetdfDIJoystick",
}


def verify_dll(dll_path: pathlib.Path) -> None:
    if not dll_path.exists():
        raise FileNotFoundError(f"DLL not found: {dll_path}")
    pe = pefile.PE(str(dll_path))
    try:
        machine = pe.FILE_HEADER.Machine
        if machine != pefile.MACHINE_TYPE["IMAGE_FILE_MACHINE_I386"]:
            raise AssertionError(f"Expected 32-bit x86 (0x014c), got 0x{machine:04x}")

        if not hasattr(pe, "DIRECTORY_ENTRY_EXPORT"):
            raise AssertionError("DLL has no export table")

        actual = {sym.ordinal: sym.name for sym in pe.DIRECTORY_ENTRY_EXPORT.symbols}
        if actual != EXPECTED_EXPORTS:
            raise AssertionError(f"Export mismatch!\nExpected: {EXPECTED_EXPORTS}\nActual:   {actual}")

        print(f"[OK] {dll_path.name}: 32-bit x86, exact 6 dinput8 exports verified ({dll_path.stat().st_size:,} bytes)")
    finally:
        pe.close()


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Usage: verify_native_dll.py <path/to/dinput8.dll>", file=sys.stderr)
        raise SystemExit(2)
    verify_dll(pathlib.Path(sys.argv[1]))
