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

Omit `--stock` to allow mods. The first start creates `.community/server/rules.ini`.
Later starts preserve it. To change the policy, edit that file and run
`python3 tools/gt3r-relay/admin.py reload`. Keep the directory private.
For multiple instances, give each a distinct Compose project, host port and
`COMMUNITY_DIR`. Use the same environment for all admin commands. The helper
keeps using `.community/rules.ini` if it already exists. On Linux, put a
custom mount under a private parent directory and give the non-root
container user permission to traverse the mount and read the rules.

**What stock means.** With `mods = off`, every room, including private rooms,
requires a client with no active mods for the current disc. Disable cars,
courses, wheels, liveries, texture packs and other enabled mods before
connecting. You can keep them installed. The games also block package
transfers and lock race display mods off. Garage tuning, tires and the
game's own settings remain host rules. This does not verify a disc against a
retail image or detect tampering with a client. Players still need matching
disc groups. With `mods = on`, each game keeps its usual lobby restrictions.

## Choose the games

One relay can host GT3, GT4 and Tourist Trophy on the same UDP port.
Each game lists its own compatible rooms. Leave out `--games` for the
existing all-games behavior. To run a GT3 and GT4 club, start with

```sh
python3 tools/gt3r-relay/admin.py start "Weekend Club" --games gt3 gt4
```

To change the list on a running server, give the complete new list.
This example adds TT and stops supporting GT3.

```sh
python3 tools/gt3r-relay/admin.py games gt4 tt
```

Native operators can set `games = gt4, tt` in the rules file and reload.
Removing the line restores all games. Disabled games cannot browse, create
rooms, link devices or join by session code. Reloading closes their active
rooms and leaves the other games running. The mod policy applies to every
enabled game. The game identifier is a client declaration.

## Choose who can race

The default is **open**. Set a policy on first launch, independently of
`--stock`. For an existing server, edit `membership` in `.community/server/rules.ini`
and run `python3 tools/gt3r-relay/admin.py reload`. Changes apply to current
players as well as new arrivals. Keep a backup of the rules before editing.

* **Open** allows anyone except banned players. Resetting a key creates
  a new player, so use a restricted policy for a closed group.
* **Approval** lets a player request entry. Match their short request
  reference to the `request` field in the operator log over a channel
  you trust. Use the corresponding `player` number for approval.
  The reference only helps identify a request. If two requests match,
  verify which player applied before approving. The requests command
  includes past applications. Check the membership list for current access.
* **Invite** lets the first player to redeem a private code register
  their key. Issue one invitation per person. Anyone with the unused
  code can claim it. The invitation label is safe to use for administration.
  You can cancel an unused invitation by label.

For approval, run these commands on the Docker host. Replace the example
number with the player number from the matched request.

```sh
python3 tools/gt3r-relay/admin.py start "League" --membership approval --stock
python3 tools/gt3r-relay/admin.py requests
python3 tools/gt3r-relay/admin.py approve 123
python3 tools/gt3r-relay/admin.py members
python3 tools/gt3r-relay/admin.py revoke 123
```

For an invitation-only club, start with this instead.

```sh
python3 tools/gt3r-relay/admin.py start "League" --membership invite
python3 tools/gt3r-relay/admin.py invite
python3 tools/gt3r-relay/admin.py members
python3 tools/gt3r-relay/admin.py cancel LABEL
```

Players select the club under **Online battle → Community servers**, then
open **Membership** in **Online battle**. For approval, choose **Request membership**.
The game checks for approval automatically. For an invitation, choose
**Enter invitation** or **Paste invitation**. The single-use code has ten
characters in two groups of five. The game ignores case, spaces and dashes.
After admission, players can choose **Public races** from **Online battle**.
A race code alone cannot grant membership.

Existing members keep access when switching between the two restricted
policies. Revocation removes membership. A ban takes precedence even if
a player is still a member. Both apply on reload. The host can still choose
whether to list a session.

### Link another game or device

1. On a client that already has access, select the community in **Online
   battle → Community servers**, then **Membership → Link another device**.
   Choose the displayed code to copy it or replace it for the next device.
2. In the other game or installation, select the same community and choose
   **Membership → Enter link code**.
   Enter the 20 characters within five minutes. Spaces, dashes and case
   do not matter. No second operator approval or invitation is needed.
3. The operator can run `python3 tools/gt3r-relay/admin.py devices` to see
   which credentials share a player number. Use that player number for
   bans, suspensions and revocation. All linked clients share the result.

Only use the code on your own devices. Someone who gets it before you
can join as you. A new code replaces the previous one. Codes are single
use and expire at the next rules reload or restart. The link itself persists.
Each membership can have seven additional keys. Existing memberships
cannot be merged. Revoking membership keeps the associations, so approving
the original number again restores access for its linked devices except
those with individually revoked keys.

### Saves and backups

Each game saves a private key per server address under `community/` in
the game's data folder. Desktop Recomp Launcher includes this folder in
save backups and cloud sync. Restoring the same game's saves on another
device restores access with the same address, without a link code. Old
`community-*.key` files migrate the next time that address is used. A
restored key takes precedence. Games keep separate server lists. Use the
linking flow for a different game, an Android installation or another
device without those saves.

**Do not share the community folder or a full backup containing it.**
A copied key grants the same access. A signature proves possession of
the key. It does not reserve a name, verify the person or encrypt racing.

### A player shared a backup

Verify the report over a trusted channel. Match the player's session and
slot to the `device` number in the server's player log, then check the
device list before revoking it. Never ask for a link code or key file.

```sh
python3 tools/gt3r-relay/admin.py devices
python3 tools/gt3r-relay/admin.py revoke-key KEY
# Undo an accidental revocation only if the key is still private
python3 tools/gt3r-relay/admin.py restore-key KEY
```

The player's original key has the same number as the player. Revoking
even that key leaves other linked credentials working. A native operator
can add `revoke_key = KEY` to the rules and reload. This blocks every
copy of the key on this relay, including cloud restores, cancels outstanding
link codes, removes active guests and closes rooms hosted by that key.
Check `devices` for unfamiliar links made before the report. Use a
player-wide ban if the whole membership is compromised. A key block
cannot prevent a new identity joining an open server.

For recovery, use an unaffected installation to link a fresh profile or
issue a new membership after verifying the player. For diagnostics ask
for the local **Settings → Disc & saves → Export diagnostics** ZIP.
A player can attach one game save or replay without sending a full backup.

### Server backups

Keep both the rules file and the Docker Compose **members** volume. Linked
credentials are stored in the volume’s `devices/` directory. Each
invitation line in the rules authorizes a single claim in this volume.
The relay writes the claim before granting access. Removing the line revokes
that grant. The volume survives normal restarts and `docker compose down`.
**Deleting the volume or restoring an older copy can make used codes
redeemable again.** If claims are lost, remove the old invitation lines
before restarting and issue new codes. Never publish the rules or claims.
Each Compose project needs its own volume and rules directory.

For a native server, use `membership = approval` and one `member = NUMBER`
per approved key, or `membership = invite` with one `invite = CODE` per
invitation. Generate a code from the repository root with
`python3 -c "import sys; sys.path.insert(0, 'tools/gt3r-relay'); import admin; print(admin.invitation_code())"`.
Store the ten uppercase characters without a dash in the rules file.
The native relay stores claims in a writable `members` folder next to
the rules file unless given `--members DIR`. Send SIGHUP after edits.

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

1. Try it locally first. Open **Online battle → Community servers → Add server**.
   Enter `127.0.0.1` on the server machine or its LAN address on another
   device. Check that **Online battle** shows the club name. Open **Public races**
   to see the list, even when there are no races.
2. To invite people over the internet, allow UDP **47631** through the
   firewall and forward it to this machine if behind a router. A TCP port
   or an HTTP reverse proxy alone won't work. Behind carrier-grade NAT,
   use a host with a reachable UDP port. For a different external port,
   set `RELAY_PORT` in `.env` and share the port too, e.g. `club.example.org:49000`.
3. Share your address with your group. In **Online battle → Community servers**, choose the
   saved server. Back in **Online battle**, choose **Create session**. Open **List publicly** in the lobby's
   race settings and confirm **Anyone on this server**. A second player with
   a compatible game and disc can now select the race under **Public races**.
   If the browser is already open, choose **Refresh**.
4. Switch back to **Invite code only** to stop new public joins. Friends
   can still join by code. Players already in the room stay connected.

## Start without Docker

With CMake 3.21 or newer and C and C++20 compilers, build just the relay.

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
* An exact `block_ip` entry also blocks the address, including other users who
  share it. Only use that when you know the address the relay sees. A Docker
  gateway can present the same address for many people. Logs mask IPs by
  default. Direct connections depend on clients honoring removals.
* A managed server requires clients supporting signed admission. When upgrading
  from the unsigned draft, replace old numeric bans with the new key-based numbers. Running
  with `--community` alone enables plain discovery without managed rules.

## Before you share the address

On an open server, anyone who can reach the relay can browse and create listings.
A server name identifies what the operator calls it and carries no verification.
Use a trusted group or restrict access on your network while testing.
Hosts can remove guests. There is no chat. The directory shows a course identifier
and occupancy. Players joining a room can see player names and may encounter
custom content. Direct peer connections can reveal network addresses to peers.
Treat server logs as private because they can include session codes.

Listings start off, disappear while full or racing, and expire after 15 seconds
without a refresh. Browsing never publishes a lobby. Selecting a community
server has no effect on where the games check for updates.
