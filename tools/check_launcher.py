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
    if manifest["mods"] != {"loader": "folder", "stores": {"gamebanana": expected}}:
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
