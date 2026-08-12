#!/usr/bin/env python3
"""Hermetic release-contract gate for the KOTOR universal port.

Audits the generated launcher, the BYO recipe, the release manifest and the
ARMHF ELF. It never executes owner Android code.
"""

from __future__ import annotations

import hashlib
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

PORT = Path(__file__).resolve().parents[1]
PUBLIC_ELF = PORT / "kotor-nextos"


def require(value, message):
    if not value:
        raise AssertionError(message)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def no_duplicates(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate JSON key: %s" % key)
        result[key] = value
    return result


def load_json(path: Path):
    return json.loads(path.read_text(encoding="utf-8"),
                      object_pairs_hook=no_duplicates)


def run(*argv):
    result = subprocess.run(argv, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, check=False)
    require(result.returncode == 0,
            "%s failed (%d)\n%s\n%s" % (" ".join(argv), result.returncode,
                                        result.stdout, result.stderr))
    return result.stdout


def check_launcher_is_generated():
    """The launcher is a build artifact of nxport.json, never hand-edited."""
    nxport = load_json(PORT / "nxport.json")
    require(nxport["schema_version"] == 2, "nxport schema drift")
    require(nxport["id"] == "kotor", "wrong port id")
    require(nxport["architecture"] == "armv7", "this port is 32-bit ARM")
    require(nxport["executable"] == "kotor-nextos", "wrong executable")

    # The launcher generator is internal NextOS tooling and is not
    # distributed; regeneration is only re-checked on internal machines.
    generator = PORT / "framework/nxbootstrap/tools/generate-port.py"
    if generator.exists():
        version = (PORT / "framework/nxbootstrap/VERSION").read_text().strip()
        with tempfile.TemporaryDirectory() as tmp:
            run(sys.executable, "-B", str(generator),
                str(PORT / "nxport.json"), "--output", tmp)
            regenerated = Path(tmp) / nxport["launcher_name"]
            require(regenerated.read_bytes() ==
                    (PORT / nxport["launcher_name"]).read_bytes(),
                    "launcher differs from the generated one; "
                    "do not hand-edit it")
        manifest = load_json(PORT / "nxrelease.json")
        require(manifest["package"]["launcher_contract"]["version"] == version,
                "launcher_contract.version does not match the vendored VERSION")

    launcher = (PORT / nxport["launcher_name"]).read_text(encoding="utf-8")
    # nxrelease refuses an armv7 package whose launcher lacks this marker:
    # some firmwares read it to pick the 32-bit library path.
    require('PORT_32BIT="Y"' in launcher, "armv7 launcher lost PORT_32BIT")
    require('/userdata/system/.local/share/PortMaster' in launcher,
            "Knulli PortMaster root is missing from the launcher")
    require('export NXCOMPAT_PORTMASTER_DIR="$controlfolder"' in launcher,
            "launcher does not publish the sourced PortMaster root to nxcompat")
    require(launcher.index('export NXCOMPAT_PORTMASTER_DIR="$controlfolder"') <
            launcher.index("export NXCOMPAT_PORT_ID=kotor"),
            "PortMaster authority must reach nxcompat before game launch")


def check_retired_artifacts():
    """Rule #34: one launcher, no secondary shell entry point."""
    for dead in ("run.sh", "nxbootstrap.sh", "nxdeployment.json",
                 "PACKAGE-MANIFEST.sha256", "NOTICE.txt"):
        require(not (PORT / dead).exists(), "retired artifact is back: %s" % dead)


def check_port_env_is_self_consistent():
    """Field lesson baked into nxrelease: port-env.sh once selected a runtime
    the package did not ship, and low-glibc devices silently lost their working
    binary. Every $GAMEDIR file it names must exist here."""
    text = (PORT / "port-env.sh").read_text(encoding="utf-8")
    for referenced in re.findall(r"\$(?:\{)?GAMEDIR(?:\})?/([A-Za-z0-9][A-Za-z0-9._/-]*)",
                                 text):
        require((PORT / referenced).exists(),
                "port-env.sh references a file the package does not ship: %s"
                % referenced)


def check_recipe():
    run(sys.executable, "-B", str(PORT / "nxextract/nxextract.py"),
        "recipe-check", "--recipe", str(PORT / "extractor.json"))
    recipe = load_json(PORT / "extractor.json")
    require(recipe["abi_order"] == ["armeabi-v7a"], "recipe must target armhf")
    committed = set(recipe["commit"])
    for rule in recipe["extract"]:
        root = rule["destination"].split("/")[0]
        require(root in committed,
                "destination %s escapes the commit roots" % rule["destination"])


def check_manifest_pins():
    manifest = load_json(PORT / "nxrelease.json")
    require(manifest["package"]["version"] ==
            (PORT / "version.txt").read_text().strip(),
            "nxrelease version does not match version.txt")
    require(manifest["release"]["max_glibc"] == "2.30",
            "public ceiling must stay at the ArkOS/R36S glibc")
    for entry in manifest["files"]:
        source = PORT / entry["source"]
        require(source.exists(), "manifest references a missing file: %s"
                % entry["source"])
        require(sha256(source) == entry["sha256"],
                "stale sha256 pin for %s" % entry["source"])


def check_public_elf():
    require(PUBLIC_ELF.exists(), "the ARMHF executable is missing")
    header = run("readelf", "-hW", str(PUBLIC_ELF))
    require("ELF32" in header, "the public executable must stay 32-bit")
    require("ARM" in header, "the public executable must be ARM")

    program = run("readelf", "-lW", str(PUBLIC_ELF))
    require("/lib/ld-linux-armhf.so.3" in program,
            "armhf hard-float interpreter expected")

    versions = run("readelf", "--version-info", str(PUBLIC_ELF))
    highest = max(
        (line.split("GLIBC_")[1].split()[0].rstrip(")")
         for line in versions.splitlines() if "GLIBC_" in line),
        key=lambda text: [int(part) for part in text.split(".")])
    require([int(p) for p in highest.split(".")] <= [2, 30],
            "public ELF exceeds GLIBC_2.30: %s" % highest)

    dynamic = run("readelf", "-dW", str(PUBLIC_ELF))
    require("RPATH" not in dynamic and "RUNPATH" not in dynamic,
            "public ELF carries a search path")

    symbols = run("nm", str(PUBLIC_ELF))
    names = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    for required in ("nxcompat_probe", "nxinput_create",
                     "nxaudio_classify_backend"):
        require(required in names, "framework symbol missing: %s" % required)

    blob = PUBLIC_ELF.read_bytes()
    leak = re.search(rb"/home/[A-Za-z0-9._-]|/mnt/ARQUIVOS|192\.168\.[0-9]", blob)
    require(leak is None,
            "public ELF leaks a build-machine path: %r" % (leak and leak.group()))


def main():
    check_launcher_is_generated()
    check_retired_artifacts()
    check_port_env_is_self_consistent()
    check_recipe()
    check_manifest_pins()
    check_public_elf()
    print("KOTOR CONTRACT: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
