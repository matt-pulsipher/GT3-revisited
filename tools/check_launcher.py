"""Check a source manifest and optionally a staged desktop package. Run from the game's root."""
from argparse import ArgumentParser
import hashlib
import json
from pathlib import Path
import re
import sys
import urllib.request
import tarfile
import zipfile

from jsonschema import Draft7Validator

# Pin the upstream schema so that a change at main never changes a test's result.
REVISION = "0ed72bb1827c3217542b5a9f3fdb5f2317ded29a"
SHA256 = "86898398101fd92e2379006f10064bf5eb741dd3f166851c3019aa835ef5b614"
GAMES = {
    "GT3": (26834, "recomplauncher.json", "src/base/app_identity.h"),
    "GT4": (26837, "packaging/recomplauncher.json", "src/gt4r/app/app_identity.h"),
    "TT": (26838, "packaging/recomplauncher.json", "build/tt-ui/gt4r/app/app_identity.h"),
}


# Restore and version migration match paths by position. Append new entries only.
SAVE_PATHS = {
    "GT3": ["saves", "replays", "config.ini", "community"],
    "GT4": ["games", "memorycard", "memorycard2", "config.ini", "spec-ii", "campaigns",
            "replays", "photos", "usb", "gt4r-options.txt", "community"],
    "TT": ["tt", "replays", "config.ini", "gt4r-options.txt", "community"],
}


def disc_ids(game):
    # Read the native release tables, including multiple revisions of one serial.
    path, table = {
        "GT3": ("src/disc/disc.cpp", "kKnownDiscs"),
        "GT4": ("src/gt4r/disc/disc.cpp", "kKnownDiscs"),
        "TT": ("src/tt/release.h", "releases"),
    }[game]
    rows = Path(path).read_text(encoding="utf8").split(table + "[] = {", 1)[1].split("};", 1)[0]
    serials = re.findall(r'^\s*\{\s*"([A-Z]{4}_\d{3}\.\d{2})"', rows, re.M)
    if game == "GT3":
        concept = Path("src/disc/region.cpp").read_text(encoding="utf8").split("const char* concept_release(", 1)[1].split("\n}", 1)[0]
        serials += re.findall(r'serial == "([A-Z]{4}_\d{3}\.\d{2})"', concept)
    return {s.replace("_", "-").replace(".", "") for s in serials}


def check(game, schema, package):
    expected, source, header = GAMES[game]
    native = re.findall(r"inline constexpr int kGameBananaGame = (\d+);", Path(header).read_text(encoding="utf8"))
    if native != [str(expected)]:
        raise ValueError(f"{header} should select game {expected}, got {native}")
    validator = Draft7Validator(schema)
    manifest = json.loads(Path(source).read_bytes())
    validator.validate(manifest)
    if manifest["repo"] != f"matt-pulsipher/{game}-revisited":
        raise ValueError("Unexpected repository")
    disc, = manifest["inputs"]
    ids = disc["check"]["ids"]
    supported = disc_ids(game)
    if set(ids) != supported or len(ids) != len(supported):
        raise ValueError(f"Expected one entry per supported disc: {sorted(supported)}, got {ids}")
    if (disc["id"] != "game" or disc["formats"] != [{"type": "file", "extensions": ["iso", "chd"]}]
            or manifest["start"]["args"] != ["{input:game}"]):
        raise ValueError("Easy Setup must pass the selected ISO or CHD as one argument")
    if manifest["saves"] != ["{data}/" + path for path in SAVE_PATHS[game]]:
        raise ValueError("Check cloud save coverage and restore order")
    if manifest.get("retroachievements") is not True:
        raise ValueError("Missing Casual RetroAchievements support")
    if manifest["mods"] != {"loader": "folder", "stores": {"gamebanana": expected},
                            "starts_with": ["mod.ini", "files", "cars", "makers", "courses", "events",
                                            "textures", "liveries", "wheels", "shaders", "replacements"]}:
        raise ValueError("Unexpected GameBanana store or loader")
    if manifest["folders"]["mods"] != [{"path": "{data}/mods"}]:
        raise ValueError("Unexpected mods folder")
    if not any(a.get("open") == "mods" for a in manifest["actions"]):
        raise ValueError("Missing open-folder action")
    if package:
        if game == "TT" and not (package / "recomplauncher.json").exists():
            archives = [p for p in package.glob("ttr-*") if p.name.endswith((".zip", ".tar.gz")) and "-source." not in p.name]
            [archive] = archives
            if archive.suffix == ".zip":
                with zipfile.ZipFile(archive) as z:
                    shipped = json.loads(z.read(archive.stem + "/recomplauncher.json"))
            else:
                with tarfile.open(archive) as z:
                    shipped = json.load(z.extractfile(archive.name.removesuffix(".tar.gz") + "/recomplauncher.json"))
        else:
            shipped = json.loads((package / "recomplauncher.json").read_bytes())
        validator.validate(shipped)
        if shipped != manifest:
            raise ValueError("The packaged launcher manifest differs from the source")
    print(f"{game} GameBanana {expected} OK")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("game", choices=GAMES)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--schema", type=Path, help="Local pinned RecompLauncher schema for offline checks")
    args = parser.parse_args()
    if args.schema:
        raw = args.schema.read_bytes()
    else:
        url = f"https://raw.githubusercontent.com/elripalda/RecompLauncher/{REVISION}/docs/recomplauncher.schema.json"
        with urllib.request.urlopen(url, timeout=30) as response:
            raw = response.read()
    if hashlib.sha256(raw).hexdigest() != SHA256:
        sys.exit("Unexpected upstream schema checksum")
    check(args.game, json.loads(raw), args.package)
