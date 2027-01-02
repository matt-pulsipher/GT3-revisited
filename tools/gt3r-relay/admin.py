#!/usr/bin/env python3
"""Local Community Server operator commands. Requires Python 3.9+ and Docker Compose."""

import argparse
import hashlib
import secrets
import os
from pathlib import Path
import subprocess
import tempfile
import time


def compose(*args):
    return subprocess.check_output(["docker", "compose", *args])


def number(value):
    if value.isascii() and value.isdecimal() and 0 < int(value) < 2**64:
        return str(int(value))
    raise argparse.ArgumentTypeError("expected a positive player or room number")


def replace(path, data):
    # Replace the file inside a mounted directory. Never expose a half-written
    # ban list, and keep the original permissions for the container user.
    mode = path.stat().st_mode & 0o777
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as output:
        tmp = Path(output.name)
        output.write(data)
    try:
        tmp.chmod(mode)
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)


def visible(data):
    # File sharing on Docker Desktop can lag behind a local rename.
    for _ in range(20):
        if compose("exec", "-T", "relay", "cat", "/community/rules.ini") == data:
            return
        time.sleep(0.15)
    raise SystemExit("Container rules differ. Check COMMUNITY_DIR and the mounted directory.")


def reload_rules():
    def recent():
        return compose("logs", "--timestamps", "--tail", "100", "relay").splitlines()

    previous = set(recent())
    compose("kill", "-s", "HUP", "relay")
    for _ in range(20):
        for line in recent():
            if line in previous:
                continue
            if b"Keeping previous community rules" in line:
                raise SystemExit("Rules rejected. The relay kept its previous settings. Check the log.")
            if b"Community moderation enabled," in line:
                print(line.decode(errors="replace"))
                return
        time.sleep(0.15)
    raise SystemExit("No reload confirmation. Check the relay log before retrying.")


def invitation_code():
    alphabet = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"
    return "".join(secrets.choice(alphabet) for _ in range(10))


def invitation_label(code):
    return hashlib.blake2b(code.encode(), digest_size=16).hexdigest()


def memberships(lines):
    # Read only the claims volume. Never print invitation secrets from rules.ini.
    claims = compose("exec", "-T", "relay", "sh", "-ec",
                     'for f in /members/*; do [ -f "$f" ] || continue; '
                     'printf "%s " "${f##*/}"; cat "$f"; done')
    used = dict(line.split() for line in claims.decode().splitlines())
    for line in lines:
        key, _, value = line.partition("#")[0].partition("=")
        if key.strip() == "member":
            yield None, value.strip()
        if key.strip() == "invite":
            label = invitation_label(value.strip())
            yield label, used.get(label)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", type=Path, default=os.getenv("COMMUNITY_DIR"))
    commands = parser.add_subparsers(dest="action", required=True)
    start = commands.add_parser("start", help="create a private rules directory and launch the relay")
    start.add_argument("name")
    start.add_argument("--stock", action="store_true", help="disable mods when creating a new rules file")
    start.add_argument("--membership", choices=("open", "approval", "invite"), help="new server admission policy")
    games = ("gt3", "gt4", "tt")
    start.add_argument("--games", nargs="+", choices=games, help="games to support on a new server")
    select = commands.add_parser("games", help="set supported games and close rooms of disabled games")
    select.add_argument("games", nargs="+", choices=games)
    commands.add_parser("invite", help="issue one single-use invitation")
    commands.add_parser("cancel", help="cancel an invitation by label").add_argument("label")
    for action in ("ban", "unban", "suspend", "kick", "close", "approve", "revoke", "revoke-key", "restore-key"):
        command = commands.add_parser(action)
        command.add_argument("id", type=number, metavar="ROOM" if action == "close" else
                             "KEY" if action.endswith("-key") else "PLAYER")
        if action == "suspend":
            command.add_argument("minutes", type=int)
    for action in ("reports", "players", "requests", "members", "devices", "reload"):
        commands.add_parser(action)
    args = parser.parse_args()
    if getattr(args, "games", None) and len(args.games) != len(set(args.games)):
        parser.error("specify each game only once")
    if args.dir is None:
        # Only mount the inner directory. On Linux the non-root container
        # must be able to traverse it without exposing the parent to other users.
        private = Path(".community")
        if args.action == "start":
            private.mkdir(exist_ok=True, mode=0o700)
        args.dir = private if (private / "rules.ini").exists() else private / "server"
    path = args.dir.resolve() / "rules.ini"
    if path.parent == Path(__file__).resolve().parent / "defaults":
        parser.error("choose a private directory outside the distributed defaults")
    os.environ["COMMUNITY_DIR"] = str(path.parent)
    action = args.action
    if action == "start":
        if not path.parent.exists():
            path.parent.mkdir(parents=True, mode=0o700)
            if path.parent == Path(".community/server").resolve():
                path.parent.chmod(0o755)
        if not path.exists():
            with path.open("x") as f:
                f.write("mods = off\n" if args.stock else "mods = on\n")
                f.write(f"membership = {args.membership or 'open'}\n")
                if args.games:
                    f.write("games = " + ", ".join(args.games) + "\n")
            path.chmod(0o644)  # readable by the non-root relay inside the mount
        elif args.stock or args.membership or args.games:
            parser.error(f"existing rules kept. Edit {path} and reload")
        os.environ["COMMUNITY_NAME"] = args.name
        subprocess.run(["docker", "compose", "up", "-d", "--build", "relay"], check=True)
        visible(path.read_bytes())
        print(f"Using {path}")
        return
    if action in ("reports", "players", "requests"):
        for line in compose("logs", "--no-color", "relay").decode(errors="replace").splitlines():
            if "community " not in line:
                continue
            kind = ("reports" if "community report " in line else
                    "requests" if "community application " in line else "players")
            if kind == action:
                print(line)
        return

    original = path.read_bytes()
    visible(original)
    if hasattr(args, "id") and action not in ("close", "revoke-key", "restore-key"):
        # A pending request may have been linked after the operator read the
        # log. Never add a second membership or moderate just that credential.
        owner = compose("exec", "-T", "relay", "sh", "-ec",
                        'if [ -f "$1" ]; then cat "$1"; fi', "sh", f"/members/devices/{args.id}").strip()
        if owner:
            parser.error(f"that device is linked to player {number(owner.decode())}. Use the player number")
    if action == "devices":
        records = compose("exec", "-T", "relay", "sh", "-ec",
                          'for f in /members/devices/*; do [ -f "$f" ] || continue; '
                          'printf "device=%s player=" "${f##*/}"; cat "$f"; done')
        print("The player number is also the original key.")
        print(records.decode(), end="")
        for line in original.decode().splitlines():
            name, _, value = line.partition("#")[0].partition("=")
            if name.strip() == "revoke_key":
                print(f"revoked={value.strip()}")
        return
    if action == "reload":
        reload_rules()
        return
    previous = original.decode().splitlines()
    remove = set()
    if action in ("members", "revoke", "cancel"):
        for label, player in memberships(previous):
            if action == "members":
                print(f"player={player or 'unused'}" + (f" invitation={label}" if label else ""))
            elif action == "revoke" and player == args.id:
                remove.add(label)
            elif action == "cancel" and label == args.label:
                if player:
                    parser.error(f"invitation was claimed by {player}. Use revoke instead")
                remove.add(label)
        if action == "members":
            return
        if not remove:
            parser.error("no matching membership or invitation")

    transient = action in ("close", "kick")
    lines = []
    mode = "open"
    for line in previous:
        key, _, value = line.partition("#")[0].partition("=")
        key, value = key.strip(), value.strip()
        if key == "membership":
            mode = value
        if action == "games" and key == "games":
            continue
        if key == "invite" and invitation_label(value) in remove:
            continue
        if action in ("approve", "revoke") and key == "member" and value == args.id:
            continue
        if action in ("revoke-key", "restore-key") and key == "revoke_key" and value == args.id:
            continue
        if action in ("ban", "suspend", "unban") and key in ("ban", "suspend") and value.split()[:1] == [args.id]:
            continue
        lines.append(line)
    if action == "games":
        lines.append("games = " + ", ".join(args.games))
    elif action == "invite":
        if mode != "invite":
            parser.error("set membership = invite and reload before issuing invitations")
        code = invitation_code()
        lines.append(f"invite = {code}")
    elif action == "approve":
        if mode != "approval":
            parser.error("set membership = approval and reload before approving requests")
        lines.append(f"member = {args.id}")
    elif action == "revoke-key":
        lines.append(f"revoke_key = {args.id}")
    elif action not in ("unban", "revoke", "cancel", "restore-key"):
        rule = f"{action} = {args.id}"
        if action == "suspend":
            if not 1 <= args.minutes <= 525600:
                parser.error("suspension must be between one minute and one year")
            rule += f" {int(time.time()) + 60 * args.minutes}"
        lines.append(rule)
    data = ("\n".join(lines) + "\n").encode()
    if path.read_bytes() != original:
        parser.error("rules changed during edit. Retry with the latest file")
    replace(path, data)
    try:
        visible(data)
        reload_rules()
    finally:
        if transient and path.read_bytes() == data:
            replace(path, original)
    if action == "invite":
        print(f"Invitation label {invitation_label(code)}")
        print(f"Share this code privately {code[:5]}-{code[5:]}")


if __name__ == "__main__":
    main()
