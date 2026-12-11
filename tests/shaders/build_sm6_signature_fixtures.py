"""Compiles sm6_signature.hlsl into the reference shaders sm6_signature_test reads.

Never run by CMake or CTest. Usage: python build_sm6_signature_fixtures.py <path to dxc.exe>
"""

import subprocess
import sys
from pathlib import Path

ENTRIES = {
    "ps_6_0": ["base", "prim", "face", "samp", "depth", "targets"],
    "vs_6_0": ["fullscreen", "vbase", "vids", "vclip"],
}


def main():
    dxc = sys.argv[1] if len(sys.argv) > 1 else "dxc"
    here = Path(__file__).resolve().parent
    source = here / "sm6_signature.hlsl"
    for profile, entries in ENTRIES.items():
        for entry in entries:
            output = here / f"sm6_signature_{entry}.{profile}.cso"
            subprocess.run([dxc, "-nologo", "-T", profile, "-E", entry, str(source), "-Fo", str(output)], check=True)


if __name__ == "__main__":
    main()
