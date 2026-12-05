"""Build a reference map .blend with the bundled third-party map builder, unchanged.

    python blender_map_library.py --map <maps/de_cache.vpk> --output <de_cache.blend> \
        [--blender blender.exe] [--vrf Source2Viewer-CLI.exe] [--work <folder>]

The builder files under third_party/map_library are byte-for-byte copies of an MIT-licensed
project (its LICENSE sits beside them). This module only drives them: it exports the map to
.glb, reads the sky, lights and cubemaps from the entity lump, and runs the map builder in a
headless Blender. Nothing here edits the copied files or their output.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

LIBRARY = Path(__file__).resolve().parent / "third_party" / "map_library"
BUILDER = LIBRARY / "map_build.py"
# SHA-256 of each copied file, so a local edit to the vendored sources is caught before a build.
VENDORED = {
    "LICENSE": "2c2f312aebe7468e968a25ac72c2b9a0fe7a898271cf8a83c80bee9c7d463fee",
    "map_build.py": "680c587e953d1d3fd60e3443f2a76de5557830430344c9ef65044a2771419da9",
    "core/__init__.py": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
    "core/converter.py": "500c54ec53b613d38104ab82fadb55f85a5dc0918ffecf6631b80f0c194f2b99",
    "core/finish.py": "4ff7246bbfdd25142036a79fc9b13060f463ede4f134455ca42114edaa9949d4",
    "core/mapcrop.py": "fc50e88ae66a618beb5468784e2c7438079c3188f368af8e705375658a013458",
    "core/maplib.py": "043fb5ef94a458583f76b55b46d2ae38b4ba15001bd53bd9d15d5e5a98e8a583",
    "core/maplights.py": "c5305efa3bc257e1e522c73bd4f605f107023297776b2bf91c6bb9193af061c4",
    "core/proc.py": "5e0c44b9404d3b00c7086cd14c4b5a1162257aede18471525f1341dd761a8323",
}
DEFAULT_BLENDER = Path(r"C:\Program Files (x86)\Steam\steamapps\common\Blender\blender.exe")


def check_vendored():
    changed = [name for name, digest in VENDORED.items()
               if hashlib.sha256((LIBRARY / name).read_bytes()).hexdigest() != digest]
    if changed:
        raise SystemExit("The bundled map builder no longer matches its source: " + ", ".join(changed))


def library_modules():
    if str(LIBRARY) not in sys.path:
        sys.path.insert(0, str(LIBRARY))
    from core import converter, maplights  # noqa: E402 - the vendored package needs its folder on sys.path
    return converter, maplights


def build(package, output, blender, vrf, work):
    check_vendored()
    converter_module, maplights = library_modules()
    package = package.resolve()
    name = package.stem
    main_package = package.parent.parent / "pak01_dir.vpk"
    if not main_package.is_file():
        raise SystemExit(f"Could not find the game's pak01_dir.vpk beside {package.parent}.")
    converter = converter_module.Converter(vrf)
    export = work / name
    glb = converter.export(package, f"maps/{name}.vmap_c", export)
    extras = maplights.extract(converter, package, main_package, name, export / "sky", export / "probes")
    extras_file = export / "extras.json"
    extras_file.write_text(json.dumps(extras.as_dict(), separators=(",", ":")), encoding="utf-8")

    output.parent.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ)
    # Every Blender run is headless and keeps the user's add-ons and preferences out of the build.
    environment.setdefault("BLENDER_USER_RESOURCES", tempfile.mkdtemp(prefix="mvm-map-library-"))
    command = [str(blender), "-b", "--factory-startup", "-Y", "--python-exit-code", "1",
               "--python", str(BUILDER), "--", str(glb), str(output), name, str(extras_file)]
    subprocess.run(command, check=True, env=environment)
    if not output.is_file():
        raise SystemExit(f"The map builder did not write {output}.")
    return glb, extras.as_dict()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--map", type=Path, required=True, help="Installed map package, such as maps/de_cache.vpk")
    parser.add_argument("--output", type=Path, required=True, help="Reference .blend to write")
    parser.add_argument("--blender", type=Path, default=DEFAULT_BLENDER)
    parser.add_argument("--vrf", type=Path, default=os.environ.get("SOURCEMVM_VRF_CLI"),
                        help="Source2Viewer-CLI.exe (default: SOURCEMVM_VRF_CLI)")
    parser.add_argument("--work", type=Path, help="Folder for the converted .glb and its textures")
    args = parser.parse_args(argv)
    if args.vrf is None or not Path(args.vrf).is_file():
        parser.error("Pass --vrf or set SOURCEMVM_VRF_CLI to Source2Viewer-CLI.exe")
    work = (args.work or args.output.parent / "map-library-export").resolve()
    glb, extras = build(args.map, args.output.resolve(), args.blender, Path(args.vrf), work)
    print(json.dumps({"glb": str(glb), "output": str(args.output), "lights": len(extras.get("lights") or []),
                      "sky": bool(extras.get("sky")), "probes": len(extras.get("probes") or [])}))


if __name__ == "__main__":
    main()
