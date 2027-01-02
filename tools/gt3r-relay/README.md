# Community Servers

Run one relay for GT3 Revisited, GT4 Revisited and TT Revisited. Each game
shows its own compatible races. Players need your address to find your server.
The official relay keeps its existing invite codes and has no public directory.

## Start with Docker Compose

On a machine with Docker Compose installed, run this from the GT3 Revisited
source directory. No game disc, game installation or submodules are required.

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
./build-relay/gt3r-relay --community "Weekend Club"
```

With a multi-configuration generator, look in `build-relay/Release`.
Omit `--community` to run the original code-only service. Existing deployments
need no changes. See [relay operation](../../docs/dev/ONLINE.md#server) for
capacity limits, logging, service management and benchmarking.

## Before you share the address

Anyone who can reach your community relay can browse and create listings.
A server name identifies what the operator calls it and carries no verification.
Use a trusted group or restrict access on your network while testing. This
version has no accounts, persistent bans, reports, chat or server-wide content
restrictions. Hosts can remove guests. The directory shows a course identifier
and occupancy. Players joining a room can see player names and may encounter
custom content. Direct peer connections can reveal network addresses to peers.
Treat server logs as private because they can include session codes.

Listings start off, disappear while full or racing, and expire after 15 seconds
without a refresh. Browsing never publishes a lobby. Selecting a community
server has no effect on where the games check for updates.
