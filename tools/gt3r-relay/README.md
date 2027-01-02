# Community Servers

Run one relay for GT3 Revisited, GT4 Revisited and TT Revisited. Each game
shows its own compatible races. Players need your address to find your server.
The official relay keeps its existing invite codes and has no public directory.

## Start a managed server

Run this from the GT3 Revisited source directory with Docker Compose and
Python 3.9 or newer. No game installation, disc or account service is needed.

```sh
python3 tools/gt3r-relay/admin.py start "Weekend Club" --stock
```

Omit `--stock` to allow mods. The first start creates `.community/rules.ini`.
Later starts preserve it. To change the policy, edit that file and run
`python3 tools/gt3r-relay/admin.py reload`. Keep the directory private.
For multiple instances, give each a distinct Compose project, host port and
`COMMUNITY_DIR`. Use the same environment for all admin commands.

**What stock means.** With `mods = off`, every room, including private rooms,
requires a client with no active mods for the current disc. Disable cars,
courses, wheels, liveries, texture packs and other enabled mods before
connecting. You can keep them installed. The games also block package
transfers and lock race display mods off. Garage tuning, tires and the
game's own settings remain host rules. This does not verify a disc against a
retail image or detect tampering with a client. Players still need matching
disc groups. With `mods = on`, each game keeps its usual lobby restrictions.

## Start with Docker Compose alone

This uses the distributed rules with mods allowed. To manage bans, first copy
[the sample](defaults/rules.ini) to a private directory as `rules.ini`. Export
`COMMUNITY_DIR` with that directory's absolute path before starting. The
helper reads this environment variable from the shell.

```sh
COMMUNITY_NAME="Weekend Club" docker compose up -d --build
docker compose logs --tail=10 relay
```

Look for your club name and `listening on UDP 47631`. To keep the same name
across upgrades, copy [community.env.example](community.env.example) to
`.env` next to [compose.yaml](../../compose.yaml) and edit it. Run
`docker compose up -d --build` after changing the settings or updating the
source. The container restarts with Docker. Stop it with `docker compose down`.
Restarting the relay interrupts relayed games and clears the directory.

1. Try it locally first. Open **Online battle → Relay server → Add server**.
   Enter `127.0.0.1` on the server machine or its LAN address on another
   device. **Browse public races** should appear with your club name, even
   when there are no races.
2. To invite people over the internet, allow UDP **47631** through the
   firewall and forward it to this machine if behind a router. A TCP port
   or an HTTP reverse proxy alone won't work. Behind carrier-grade NAT,
   use a host with a reachable UDP port. For a different external port,
   set `RELAY_PORT` in `.env` and share the port too, e.g. `club.example.org:49000`.
3. Share your address with your group. In **Online battle**, choose the
   saved server and **Create session**. Open **List publicly** in the lobby's
   race settings and confirm **Anyone on this server**. A second player with
   a compatible game and disc can now select the race under **Browse public races**.
   If the browser is already open, choose **Refresh**.
4. Switch back to **Invite code only** to stop new public joins. Friends
   can still join by code. Players already in the room stay connected.

## Start without Docker

With CMake 3.21 or newer and a C++20 compiler, build just the relay.

```sh
cmake -S tools/gt3r-relay -B build-relay -DCMAKE_BUILD_TYPE=Release
cmake --build build-relay --config Release --target gt3r-relay
mkdir -p .community
cp -n tools/gt3r-relay/defaults/rules.ini .community/rules.ini
./build-relay/gt3r-relay --community "Weekend Club" --rules .community/rules.ini
```

With a multi-configuration generator, look in `build-relay/Release`.
Omit `--community` to run the original code-only service. Existing deployments
need no changes. See [relay operation](../../docs/dev/ONLINE.md#server) for
capacity limits, logging, service management and benchmarking.

## Moderate a server

Players can choose **Report player** in the lobby's race settings, pick a
player including the host, then choose name, livery, conduct or cheating.
The operator receives player numbers and a category. Reports are limited
to one per 30 seconds per reporting seat and never automatically ban anyone.

Use these commands on the Docker host, replacing the example numbers with
ones from your own logs. Review the report before taking action.

```sh
python3 tools/gt3r-relay/admin.py reports
python3 tools/gt3r-relay/admin.py players
python3 tools/gt3r-relay/admin.py kick 123
python3 tools/gt3r-relay/admin.py suspend 123 60
python3 tools/gt3r-relay/admin.py ban 123
python3 tools/gt3r-relay/admin.py unban 123
python3 tools/gt3r-relay/admin.py close 987
```

* **Players** shows recent membership events in the retained container logs.
  **Reports** shows complaints. The `player` field identifies the subject,
  `reporter` the sender, and `room` the room number. **Close** takes a room
  number. Removing the host closes the room. **Kick** permits rejoining.
  Suspension takes minutes. Bans and suspensions persist in the rules file.
  Logs rotate and can disappear on container replacement. Archive any history
  you need privately. There is no remote administration port.
* For native deployments, edit [the rules](defaults/rules.ini) and signal the
  relay with `SIGHUP`. On hosts without that signal, restart to load persistent
  rules. A suspension in the file uses a UTC Unix expiry in seconds. Remove
  a `kick` or `close` entry after applying it, as each reload repeats it.
  Invalid files stop startup or leave the previous live rules in force.
  Changing `mods` closes active rooms so everyone reconnects under the new rule.
  Other rooms stay open during individual bans and removals.
* Player numbers are generated separately for each server and saved locally.
  A player can reset or change this number. It is not an authenticated account.
  An exact `block_ip` entry also blocks the address, including other users who
  share it. Only use that when you know the address the relay sees. A Docker
  gateway can present the same address for many people. Logs mask IPs by
  default. Direct connections depend on clients honoring removals.
* A managed server requires clients supporting the rules handshake. Running
  with `--community` alone enables plain discovery without managed rules.

## Before you share the address

Anyone who can reach your community relay can browse and create listings.
A server name identifies what the operator calls it and carries no verification.
Use a trusted group or restrict access on your network while testing.
Hosts can remove guests. There is no chat. The directory shows a course identifier
and occupancy. Players joining a room can see player names and may encounter
custom content. Direct peer connections can reveal network addresses to peers.
Treat server logs as private because they can include session codes.

Listings start off, disappear while full or racing, and expire after 15 seconds
without a refresh. Browsing never publishes a lobby. Selecting a community
server has no effect on where the games check for updates.
