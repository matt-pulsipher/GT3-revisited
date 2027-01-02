# Online battle

Revisited runs its own multiplayer sessions over UDP. The disc's Arcade
entry labelled **i.LINK Battle** is a shortcut to this lobby. There is no
i.LINK implementation. The main menu and `gt3r --screen online` open the
same page (`src/app/online_lobby.*` and GT3's `src/app/screen_online.cpp`).

`gt3r --host` and `gt3r --join <code>` start in the lobby (over the title menu) with a session opened from its
start page, as Create session (Host a race when no relay server is set) and Join with code would
(`LaunchSession`, `src/app/online_lobby.h`; any game on this engine reads the same two options). The host prints
`Session code: ABCD-EFGH` (or `Hosting on port 47630 (LAN address ...)`) on standard output and in the log once it
is known. Joining fills in the code on the start page, so a code the relay does not know is one Cross from editing.

## Model: every player owns their car

- Each player runs **only their own car**, on the exact core (GT3's own race step,
  `sim::exact`; docs/dev/RACE.md "Races on the exact core"), at 60 steps a second, and
  sends that car's state after every step.
- An online race is a `race::ExactField` with the i.LINK battle's race rules
  (`Conductor::BattleMP`): start type 1 (four seconds on the grid), the lobby's laps, the
  lobby's tyre wear (the split-screen battle's setting 2 when the host turns it on; none
  on dirt, as that conductor gives), no catch-up. Each player's car takes their own ASM / TCS: the game's Options
  (`[options] assist_asm` / `assist_tcs`), which the start page and the lobby set too
  (`OnlineLaunch::asm_on` / `tcs_on`); the race entry's flags in every state tell the other
  machines, whose prediction for that car is built for them. Every machine runs **NTSC-U rules at 60 steps a second**,
  whatever disc it has (`ExactFieldOptions::rules`, set by `RaceScreen::exact_options` for
  online races; offline races follow their disc's release), so everyone in a race shares
  one physics.
- The other players' cars are **posed** cars of that race (`ExactRace::set_posed`,
  `ExactRace::pose`; docs/dev/RACE.md):
  - before every step their records take the prediction's motion (`pose_motion`:
    position, velocity, attitude and rates, body axes, speeds, the road segment, the
    steering, pedals, gear and engine speed);
  - their own phases are skipped;
  - they take part in phase 11 (our slipstream and the AI's view of them) and in the
    collision step, whose body starts back along the posed motion (the pose is the end
    of the step); the step's result for them is thrown away;
  - the race flow, the ranking and the gap matrices run on them as on every car: their
    laps, place and finish are what this machine sees. The results take the owners'
    finish times (Finish messages).
- A car–car contact is solved with both bodies as usual, but only our car keeps the
  result. The remote player's machine solves the same contact for its own car, so both
  sides feel the hit.
- `race::RemoteCar` predicts a remote car "now": a one-car exact race of that car runs
  on from each state with its owner's newest pad frame ("Feel and fairness" below). When
  a new state lands, the jump between the shown car and the new prediction is blended out
  over about 0.1 s, so cars glide instead of popping. Collisions use the unblended
  prediction.
- A machine whose disc program the exact core does not know (`ProgramData::load`
  refuses it) cannot race online: its lobby refuses Ready and Start with the reason.
- **Whose rules.** Every disc of Gran Turismo 3's code races online on NTSC-U's rules and GT3's
  own tables (`race::online_rules`, `online_program_data`), so its releases share lobbies. A
  Gran Turismo Concept disc races on its own release's rules and tables, as its offline races
  do: its lobby holds players on that same disc alone ("Discs" below).

Why owner authority and not lockstep (yet)? Online play was built on a physics that was
deterministic only on the same build (float results differ between compilers and CPUs), so a
lockstep game would have desynced across platforms. Owner authority tolerates different builds and
platforms and packet loss, adds no input delay, and scales to six cars. The cost is that
contacts are approximate (each side sees the other car up to one-way latency late) and
nothing stops a modified client from lying about its car.

### Later: input-only lockstep

The exact core changes the first reason. Its step is the same bit for bit on every
platform (`ee::F` is integer code; `ee_double_platform_hash` and the exact tests pin
arm64 against x86-64), so machines that start a race from the same setup and feed it the
same pad frames compute the same race. That would allow, later:
- **Lockstep:** every machine runs every car from all players' pad frames (each state
  already carries the newest three); a step runs once every frame for it is in. No
  prediction, contacts exactly alike everywhere, a few bytes per step; it costs input
  delay of about half the slowest round trip and a stall when frames are late.
- **Rollback:** run on with predicted frames and re-run from a copy of the race
  (`ExactRace` is copyable) when a real frame differs: no input delay, at about 20 µs per
  car and step re-run (M-series; the EE's divider, run digit by digit, is about half of it).
- What it needs: the same rules and program tables on every machine (NTSC-U rules, as
  now), the same race setup (each car's parameter block from each disc's database: the
  lobby already compares its digest exactly, "Regional discs" below), and the same
  exact-core build (a core version in Hello).
- In GT3's i.LINK battle every console's race starts its random draws from the session's
  shared seed, a hint that it ran lockstep itself.

Not built.

## State (protocol 8)

GT3 0.11–0.12 and GT4 0.4–0.5 use protocol 8. It keeps protocol 7's race motion
and changes the lobby messages. Both games require confirmation of a mod course. GT3 includes
the wheel offer in the car descriptor. The relay matches major and minor game
versions, so protocol 7 players stay on the GT3 0.10 and GT4 0.3 lines.

The game version also separates clients that can read the same packets but build
different cars. GT3 0.12 corrects the reverse ratio on mod cars with certain donor
gearboxes. A 0.11 client can reject the resulting car digest. GT4 0.5 adds mod car
handling options and sound files that 0.4 cannot share. These changes require
separate lobbies even with the same protocol number.

A car's state is 133 bytes on the wire with three frames of history when one repeats,
136 while steering (every frame different), at most 145. A race datagram carrying it is
about 152 bytes while steering (164 through the relay, plus 28 bytes of IP/UDP header),
sent 60 times a second: about 79 kbit/s per stream, 80 kbit/s at the busiest second; a host still
forwarding four other players' states sends up to 0.35 Mbit/s on one channel (measured in
`net_relay_traffic_per_link`, with pings and contacts). A full field forwarded on one channel (31 other cars) is
about 2.5 Mbit/s; the relay's racing guard is 3 Mbit/s.

| field | encoding |
|---|---|
| player, tick | u8, u32 (the owner's step; newer replaces older) |
| race clock | s32, 1/3000 s (negative in the countdown) |
| flags, laps | u8 (bit 0 rev limiter, bit 1 respawn, bit 2 pit ghost zone, bits 3–7 remaining service rounded up to tens of ticks), u8 |
| entry | u8 pedal style (3 bits), steering-wheel type (3), ASM, TCS; u8 control source (2 bits), driver kind (4) |
| position, velocity | 3 × f32 each, the record's floats bit for bit (physics frame, Z up) |
| heading, pitch, roll, yaw rate | f32 each, bit for bit |
| engine speed, steering command, axle speeds | f32, f32, 2 × f32, bit for bit |
| pitch and roll rates | f32 each, bit for bit |
| wheels | rim speed and suspension coordinate, f32 each, bit for bit |
| gear, clutch state | u8, u8 |
| pad frames | count + up to 3 frames, newest first: flags u8, kind / shift / back / third bits u8, steer s16, throttle u16, brake u16, back u16 and third u16 when not 0; a frame equal to the one before it is one byte (0xFF) |

A state whose floats include an infinity or NaN (exponent 255) is refused. A car takes the pitch and roll
rates within 32 rad/s, the rim speeds within 256 m/s and the suspension within 0.5 m either way (`net::bounded`):
no car comes near them, and a forged value past them would run a step without end.

Not sent; the receiver derives them (`race::complete_snapshot`): the race time, the
course-frame CoG and velocity, the heading's rotation and the speed (the cheat checks
read them), the brake lamp. Everything else a remote car needs to be drawn and heard
(wheels, suspension, smoke, engine) comes from its prediction shadow's own record.

The pad frames are exactly what the owner's car read: the shadow drives on with the
newest, and a lost datagram loses no frame (what a lockstep game would need).

## Session (`src/net/`)

- `socket.*`: non-blocking UDP (BSD sockets / Winsock). The host socket is
  dual-stack IPv6. On macOS and iOS it takes the port for IPv4 first and binds the
  dual-stack socket on it: there a dual-stack bind is not checked against IPv4 sockets,
  so a host on a port another program holds for IPv4 would hear none of its IPv4 guests.
  Name resolution goes through `getaddrinfo`, preferring IPv4.
- `lookup.*`: a name looked up on a thread of its own. The lobby's start page looks up the relay
  server's or the host's name this way before it opens the session, since a lookup can take half a
  minute on a broken network. Meanwhile the page says what it waits for and takes only Back, which
  gives up. The system's lookup cannot be stopped: the thread of one given up ends by itself and
  nothing waits for it. An address in numbers opens at once. A side of the lobby hears of the session
  once it is open (`session_opened`); a failed lookup leaves the start page with the reason.
  `Session::join`, `host_via` and `join_code` given a name alone wait for it (scripted runs, tests).
- `protocol.*`: the datagram format and messages (`Msg`). Every datagram is
  `"GT3N"`, protocol version, cumulative ack, then reliable messages
  (sequence numbered, resent until acked, delivered once in order) and
  unreliable ones (states, pings).
- `session.*`:
  - **Lobby (star).** The host is player 0; up to five clients join.
    Hello → Welcome (with a random session token) / Reject (full, racing,
    other protocol), Roster, Settings, Car (each player's car, colour,
    ready). The host's Load carries course, laps and grid. Each race screen
    sends Loaded once its scene is built. Go carries the countdown start in
    the host's clock. When Go arrives before the first ping reply, the client
    waits for that measurement and translates the original start time. Each
    subsequent reply can refine the estimate without starting a second countdown.
  - **Settings:** course, laps, *ghost above* a round trip (default 150 ms;
    0 = always contact), the car rules ("Lobby car rules" below), then the allowed
    tire types (u16), tire wear (u8) and the car settings rule (u8), then the CPU cars
    ("CPU cars" below), then the favorites rule (u8) and the mod course flag (u8).
    A mod course adds its package hash, size and name ("Mod courses" below).
    The mods byte keeps the mod car flag in bit 0. Bits 1–2 carry the host's [HUD overlay rule](../OVERLAYS.md#online-races)
    (0 off, 1 player data only, 2 full, 3 treated as off). Older hosts send zero for both bits and
    older readers mask bit 0. Load captures the rule for that race. Only a connected session in
    the racing phase can use it. The host preference is `[online] hud_overlays` (`off`, `player` or `full`).
  - **Capabilities.** Hello includes a byte of what the game supports
    (`net::kCaps` with flags 1 for tire wear and 2 for the favorites rule).
    The host refuses the start with tire wear on while a player's game
    lacks it ("Bob's game is too old for tire wear"): that game would race its car without
    wear. The same with the favorites rule on: that game would not hold its player to it.
  - **Race traffic (mesh).** Each Hello lists the client's LAN endpoints. The
    roster gives every player's endpoints: the address the host sees, then
    the LAN ones. Clients send "punch" datagrams (`"GT3P"` + session token) to
    every candidate of every other client at once, which opens both NAT
    mappings (UDP hole punching). Once both directions are heard, the pair
    has a direct link and reports it to the host. The host relays states
    only for pairs without one. A pair that fails within 6 s stays relayed
    and retries every 30 s. Lobby, finish and retire messages always go
    through the host.
  - **Receive thread.** Datagrams are read and timestamped on arrival, not
    when the game loop next polls. Two 60 Hz loops otherwise bias every
    measurement by up to a frame.
  - **Clock sync.** Ping/Pong carry four timestamps (NTP). The round trip
    excludes the other side's hold time. The offset comes from the
    minimum-round-trip sample of the last 16, taken every 250 ms. Over
    loopback with a 5 s skew: offset error 0.01 ms, start instants 0.01 ms
    apart. The race screen re-reads the start time every frame while the
    estimate improves. Once racing, a change is eased in (the race clock runs
    at most 5% fast or slow) rather than jumping: over a long link the
    estimate moves by a few ms whenever the best sample leaves the window.
  - **The start signal** (`start_delay.*`). Once everyone has loaded, the host sends Go with a
    countdown start that lies ahead, so that every machine hears it first. The full delay is
    1,500 ms. The host shortens it when the lobby showed every guest's link to be steady: a
    direct link whose pings were all answered for 5 s, each within 20 ms or a quarter of the
    average round trip. The delay is then 300 ms for a stall, two resends (1.5 round trips
    each, 100 ms at least), half a round trip and 100 ms for the machines' frames, by the
    slowest guest: 600 ms at 0 ms, 750 ms at 100, 1,100 at 200, 1,450 at 300. A guest that is
    relayed, new, uneven, silent for 400 ms or slower at the start than in the lobby keeps the
    full delay for everyone. Only the host decides, and the message is the same either way, so
    any two versions race together.
    Until a guest answers the signal, or the countdown starts, it gets another copy of it 60
    times a second (unreliable, the message unchanged), so a lost one costs a frame.
    A guest that hears the signal late still starts on the shared clock: it runs the
    countdown steps it missed, 30 a frame at most, and shows that much less of the countdown.
- Peers time out after 8 s of silence. Bye is sent on close.
- `net::online()` is the session shared by the lobby and the race screen.

## Cars

Each player's car travels as a version 2 `game::OnlineCar` descriptor
(`src/game/net_car.*`). The host relays `CarInfo` to everyone, including late joiners.

- **Disc car:** its database label.
- **Garage car (GT Mode):** the base car, its 27 fitted part ids, the user
  settings, the engine condition and the wheel (~480 bytes). Every machine
  rebuilds the car from its own disc: the race's parameter block from its
  equipment (`race::exact_online_source`), the spec the lobby's rules read
  (`game::online_car_spec`, the same path as GT Mode's `car_spec`). The lobby lists the GT Mode garage first. A
  garage car keeps its own paint. Remote cars use their real spec, since
  weight and size count in contact. Its parts and settings must be ones GT Mode
  can give the car ("Legal setups" below). A mod car bought in GT Mode is a
  garage car that also carries its package's SHA-256 and size and its donor,
  so a player without the mod is offered it as for a mod car from the list
  ("Mod cars").
- **Mod car:** its label plus the SHA-256 and size of its package and its
  donor car (below).
- **Arcade car:** a car of the arcade's class lists (database table 35, e.g.
  `nsx_s_zero_97_290`), with its base car. Every machine builds it as the arcade
  races it (`race::arcade_car_on`): the variant's parts with its arcade tyres for the
  course (stage 10 "racing"; dirt courses stage 12). A variant based on a mod car
  carries that car's package, donor and wheel offer too. Road cars' arcade tyres
  (`arc_normal`) equal their stock `normal` ones; race cars' `arc_racing` grip more
  than their stock tyres (GT-One: μ 1.70 against 1.59). A mod car chosen from an
  arcade class keeps the variant's settings and tyres when shared.

### Discs

The host lets in only players whose disc matches its own (`net::OnlineDisc`, sent at the end
of Hello, after the capabilities; `game::online_disc`). Every Gran Turismo 3 release in the known list, with its own
files, is one disc, `gt3`, whatever its region. Any other disc matches only the same files
(`files:<DiscInfo::digest>`): a Gran Turismo Concept release, a modified copy of a release,
a disc the game does not know (a mod under its own serial). Courses
and the program's own changes are not compared one by one, so different files never race
together. The refusal names both discs ("the host plays a Gran Turismo 3 release, you an
unrecognized disc (SCEF-50294); discs must match"). An older game sends no disc and counts
as `gt3`; an older host ignores it.

### Tires and settings
GT3's own i.LINK battle races each car as its menu chose it. Here the lobby also lets each
player choose the car's tires and change its settings (public issue 304); the host decides
which tires and whether tuned cars may race ("Lobby car rules").
- **Tire types** (`game::kTireTypes`): a tyre stage (the tyre records' +0x10). 0 is the
  car's own set ("Stock tires"), 1 sports, 2 to 8 the racing compounds from super-slick to
  super-soft, 9 simulation: the tune shop's sets, the names GT3's parts pages give them.
  10 and 11 are the arcade's racing and drift sets (its car page's RACING / DRIFT).
- **Which a car has** (`game::online_tire_choices`): a disc, mod or garage car's sets that
  GT Mode fits on it (`fittable_parts`: the shop's record for the goods 56 + type and its
  rear goods); an arcade car's sets the database has for its base car, its own two and the
  shop's. The lobby's **My tires** row steps through those the host allows.
- **How they travel.** A garage car's tires are its tyre parts (the choice replaces both;
  GT Mode can fit a rear set apart, and both axles then count for the rule). A disc, mod or
  arcade car's choice, and a disc or mod car's settings, trail the digest: u8 tire type
  (0xFF the car's own), u8 flags (1: the settings follow, in the garage car's order). A mod
  car's donor comes first then, empty or not, since 0.5.0 and later read a donor there.
  Older games ignore them and build the car as listed: their digest differs, so they refuse
  it ("is different on this disc") rather than race another car (`net_car_lobby_tires_wire`).
- **Settings** (Cross on the lobby's **Car setup** row): the sliders GT Mode's Settings pages open for
  the car's parts, with their ranges and texts (`game::slider_range`, `slider_set`,
  `setting_text`), then "Stock settings", "The garage car's settings" (a garage car) and back.
  A stock disc car's parts open few of them; a race car's most. Arcade cars race with the
  arcade's settings. The settings stay in the lobby: the GT Mode garage keeps its own. The
  host allows changed settings or not with the **Car settings** rule ("Lobby car rules").
- **Legal.** A disc or mod car with lobby tires or settings is checked as a garage car of its
  parts with those tires (`garage_setup_problem`), on every machine (`online_car_here`); an
  arcade car's tires must be ones its base car has (`net_car_tires_disc`).
- **Kept** per car in the config (`[online_tune]`: `garage3.<car>`, `arcade.<arcade car>` or the
  car's label = `tires=7;settings=...`), dropped when the car no longer has those tires or the
  settings no longer fit it (a garage car changed since).

### Custom colours
A disc, mod or arcade car in a custom paint colour (`race/custom_paints.h`, docs/dev/CUSTOM_PAINTS.md)
sends the colour, not its index: indices past the disc's paints differ between machines.
`game::set_online_car_paint` puts the colour's finish in `paint` (what a game without the
colour shows) and its RGB in `OnlineCar::color`, which travels in the lobby block after the
tires and settings: flag 2 in its flags byte, then u8 R, G, B. Older games stop reading after
the settings. A colour is no physics, so the digest does not change. Each machine turns the
colour into its own paint index with `game::online_car_local_paint` (`race::received_paint`:
the installed colour with that RGB and finish, else one added for the session, not listed in
the pickers), for the lobby's chips, the race (`configure_online_field`, `resolve_online`) and
the host's CPU cars (their `net::Settings` paint is the finish; the colour is in their
descriptor). Garage cars wear their own paints. A mod car's colour is flag 8 instead, and its
livery flag 16: 0.8 games refuse a mod car's descriptor with flags 2 or 4 and pass over unknown
ones, so they show its paint. Tests: `custom_paint_online_car`, the
`online_car` fuzz target.

### Liveries
A disc, mod or arcade car wearing a livery (race/custom_paints.h) sends its package's SHA-256 and size
in the lobby block after the colour (flag 4; older games stop before it). The package
(`game/livery_package.h`) is built once per livery from the installed folder and holds only what
was painted: each picture's coverage against the template (`gtm1::livery_coverage`) as its alpha,
unpainted pictures left out, livery.ini written afresh. It travels like a mod car's
(`offer_package` / `request_package` / `take_package`, through the host, in the lobby). Receiving
(Settings → General → Other players' liveries, `[online] liveries = show | ask | off`, ask by default): the package is parsed and validated against this disc (its model and paint here, every
picture keyed by one of that car's textures in that paint, PNGs within `Pack::kMaxSide`, at most
64 files within the package limit) and installed as `mods/downloaded_liveries/liveries/dl-<12 hash digits>/`, each
picture written as our own re-encoding of it (never the sender's bytes: the system's thumbnailers
and media scan then only read our encoder's output).
A mod car's livery (`mod:<label>`, flag 16) is checked against the installed copy of the car
(`race::livery_textures`), so it is asked about only once that car is here.
`online_car_local_paint` finds it by hash (our own by `race::note_livery_hash`); until then, or
when refused, the car shows the livery's paint (and colour). Measured on localhost: a stripe and
roundel on the R34's side, 5,844 bytes, installed and raced by the guest. Tests:
`livery_package_disc`, `livery_mod_car_disc`, `livery_online_car`, fuzz `livery_package` and `online_car`.

### Regional discs

Players on NTSC-U, PAL and NTSC-J discs share lobbies. Each machine builds the other
players' cars from its own disc, so a car races only where it is the same car.

- **Parameter block digest.** Every descriptor carries the SHA-256 of the car's parameter
  block P as an online race builds it (`game::online_car_params` / `online_car_digest`:
  `sim::exact::race_params` of the descriptor's equipment through `exact_online_source` and
  `exact_equipment`, with GT3's own tables (`ProgramData::gt3_tables`: a disc's changed
  tables are its offline races') and NTSC-U's rules at 60 steps a second as every online race, a road
  course, ASM and TCS on, the descriptor's engine condition). P is what the race reads of the
  car: mass and extents, engine curves, gearing, tyres, suspension, aids. Names, prices and
  model ids are not in it, so a car whose records differ only there is the same car. An
  electric mod car's drive (`sim::exact::ElectricDrive`: on, and its regen) is outside P too;
  a game without the drive (0.6.6 and earlier) builds that car on its donor's engine, whose P
  differs, so the two games see each other's electric car as different.
- **Compared exactly.** The exact core builds P bit for bit alike on every platform: the
  digests of 316 cars of the NTSC-U disc fold to the same value on arm64 and x86-64, and so do
  the PAL and NTSC-J discs' (`net_car_params_disc`), and a synthetic set is pinned
  (`net_car_params_digest_platform_hash`), with no rounding. The lobby's digest is the race's own: the block a remote car gets in an online
  race equals it (`net_exact_lobby_digest_is_the_race_params`).
- **The check** (`game::online_car_here`, tested in `net_car_here_regions`,
  `net_car_here_disc`). For every other player's car each machine reports one of:
  - **not on this disc**: the car, a part, its arcade car or a mod car's donor is not in this
    database;
  - **different on this disc**: this machine's digest differs: this disc's data for the car
    differs where it reaches P (another engine curve, body size, gear set, tyre, suspension);
  - **no model on this disc**: no `cars/day/<model>` for the body the race would draw;
  - **not a legal setup**: a garage car with a part or a setting GT Mode cannot give it,
    with the reason ("Bob's car is not a legal setup: front spring rate out of range";
    "Legal setups" below). It is checked after the digest, so another region's car that
    builds differently reads as different;
  - fine.
  A mod car not installed here whose donor is here is not refused (download, else a
  stand-in), from the list or from a garage (`game::online_car_is_mod`). Once installed it
  is checked like the others:
  its package fixes the definition, but it is built over its donor from this disc's
  database. A garage mod car is then checked as a garage car: the digest, then its setup
  (`net_car_garage_mod_car`).
- **Arcade cars** are found by their arcade label. Their base car may have another label on
  another disc (`viper_gtsr_oreca_00_597`: `dodge_viper_gtsr_oreca_00` on NTSC-U,
  `viper_gtsr_oreca_00` on PAL and NTSC-J). A descriptor with a digest builds on this disc's
  base car, and races when the digests match, drawn as this disc's base car
  (`game::online_car_base`); one without a digest is refused.
- **Wire.** The 32-byte digest follows the wheel offers. A garage mod car's package and
  donor follow the digest. For an arcade mod car, lobby flag 32 adds its package hash,
  size and donor after any colour and livery (`net_car_digest_wire`, `net_car_arcade_mod_car`).

What the discs build differently (`net_car_params_regions` with `GT3R_COMPARE_DISC`: every
car, every arcade car, and every car with each of its upgrade parts alone, 9,962 builds):
- Course physics (road, walls, checkpoints, grid: course slot 28), the AI driver sets and the
  i.LINK course list are identical on every disc.
- NTSC-U 1.10 against 1.00, and NTSC-U against PAL: every block alike (PAL's car data
  differs only in names, prices and model ids, none of which reach P).
- NTSC-J: 7 cars and arcade cars build another P, and 265 garage builds of them: four engines
  (the Impreza WRX under 3 labels and the Integra Type R rev lower, 7,500 / 8,000 rpm; the
  arcade `impreza_wrx_00_281` and `integra_r_98_200` with them) and one collision box
  (`s2000_e_99` is 1 cm shorter). `celica_ss2_97` differs only in its catalogue power, which is
  not in P: it races. `s2000_a_99_ext` and `s2000_e_99_ext` are not on it.
- PAL has no body model for 17 cars: `_996_gt3`, `diablo_gt_00`, `stratos_00`,
  `stratos_wrc_00`, `lotus_99t`, `mclaren_mp4_5b`, `williams_fw11`, `williams_fw16b`,
  `sample002`..`sample010`. Its arcade cars `vauxhall_vx220_00_147` and
  `vauxhall_astra_race_00_461` are not on the other discs.

Cars that race in a mixed lobby:

| discs | cars | arcade cars |
|---|---|---|
| NTSC-U + PAL | 227 of 244 | 72 of 72 |
| NTSC-U + NTSC-J | 237 of 242 | 70 of 72 |
| all three | 220 of 242 | 70 of 72 |

### Legal setups

A garage car's descriptor names its parts and settings, and every machine builds the car
from them, the prediction shadow included. A part or setting value that GT Mode can
never give the car would race as sent. So each machine checks a received garage car
against its own disc's GT Mode rules (`game::garage_setup_problem` in
`src/game/gt_setting.cpp`; `online_car_here` refuses the car, and `online_car_facts` /
`car_meets_rules` refuse the player's own car the same way):
- **Parts.** Each of the 27 slots holds the car's stock part or the record GT Mode
  fits for a goods the car can own (`game::fittable_parts`): the tune shop's goods for the
  car (`find_part`: the table's first record with +0x08 = the car and +0x10 = the stage),
  bought and fitted, a tire set's rear goods with its front ones, and the stock parts'
  own goods, which the change-parts pages fit back. Dirt tires are never fitted (the race
  puts them on); the wheel slot is 0 or stock. An NA tune and a turbo kit are never both
  off stock: fitting one restores the other's stock part.
- **Settings.** Each word is either its parts' stock value (`sim::stock_settings`) or a
  value one of the Settings page sliders that sets it can give. That slider's page must
  open (the locks), it must have two values or more, and the value must lie in its range
  from the fitted part records (`slider_range`, GT Mode §14). No page sets the motion
  ratios, the turbo words or the ASM gains past the first, so those must stay stock.
- **Gears.** A gearbox with stored ratios keeps them. A computed box's ratios come from
  the generator (physics §6.7) with the parts fitted when the box was fitted or its auto
  level last moved. Parts fitted later leave the ratios as they are. The gear sliders keep
  each ratio within the ranges around a reference final drive. Neither the reference final
  nor those parts travel with the car. So each gear's bounds are the generator's over every
  rev adder (engine balancing, an NA tune or a turbo kit), drivetrain and driven tire the
  car can have, and every final the final slider allows. The generator grows with revs and
  tire size and falls with the final, so the ends of each range are enough. The reverse
  uses the stock auto level and final.
- **Engine condition** needs no check: any value gives an output factor (97 % to 100 %
  for wear and running in, times 100 % to 105 % for fresh oil) that a GT Mode car reaches.
- **Tested.** `net_car_setup_rules` covers an invented car (no disc). `net_car_setup_disc`
  covers every disc car on NTSC-U, PAL and NTSC-J: stock, with each tune-shop upgrade
  alone, and with the adjustable gearbox and its sliders at their top ends, then every
  other upgrade, then every slider at its bottom end (8,765 garage cars on NTSC-U). All
  of them are legal. Each car with a spring, a gear ratio or another car's suspension
  past them is refused (724 of 724).

## CPU cars

The host can fill the grid's empty places with CPU cars (issue 128). The lobby's **CPU cars** row
(**View CPU cars** for the other players) shows how many and their skill (Left / Right changes how many); Cross opens their page, an `OpponentGrid` as
Quick race's custom race has it: how many, where the players start among them, a skill for all, then each car
(Cross: its car page, any disc car or arcade car that meets the lobby's car rules; Left / Right: its skill).
Everyone else sees the page read-only, and the CPU cars in the player list. The host's lineup is kept in
`[online_cpu]`.

- **Room.** Up to 16 players (`net::kMaxPlayers`) and 32 cars in all (`net::kMaxRaceCars`), no more than the
  course's field holds (`course_field_size`: 32 where the course has racing lines, the places past its own grid
  made along its main line, `race::FieldConfig::made_grid`; else its grid slots). The lineup
  shrinks as players join (the host resends it on every roster change). The host refuses the start when the
  players alone are more than the grid holds ("This course's grid has room for 5 cars"); before, every machine
  but one refused the race.
- **Ids and wire.** CPU car k races as id `net::kCpuId + k` (0x80..0x9E), never a player's. Settings carry the
  lineup (`Settings::cpu`: paint, skill and the 16 bytes of driver overrides, `cpu_place`: how many start
  ahead of the players); each car's descriptor travels as a `CarInfo` for its id, so every machine checks it as
  it checks a player's car ("Regional discs"). The Load's grid holds their ids around the players.
- **Driver overrides, not skills.** A skill is the arcade race of that difficulty's driver overrides
  (A{E,N,H,P}ST0001, dirt A?AD0001), whose values differ between releases (NTSC-J's Hard is 100/100/100). The
  host sends the bytes its own disc gives, so the host's car and every machine's prediction drive alike.
  A Gran Turismo Concept disc has no such races: it tunes its opponents per car and level. There the skills
  are its single-race levels, Normal, Professional and Ace, and a CPU car takes the overrides of its own
  class entry's single race at that level (`game::concept_cpu_driver`: the entry's code with its last
  character raised by the level, as Single Race does; its entry of the course's kind, dirt or road, else
  its other one; a car no class lists, its race under Tokyo-Geneva's names `A_<car>_000n` where the disc
  holds one). No original mode has CPU cars online, so this is our rule. Quick race's custom race does the
  same on a Concept disc, and runs on the player's car's own race at Normal.
- **The host runs them**, as opponents of its own race (`FieldConfig::opponents`, `opponent_sources`: as every
  machine builds the car, `exact_online_source`; `opponent_drivers`). Every other machine poses them as it poses a
  player's car (`FieldConfig::Remote::driver`). Running them on every machine instead would not stay together: each
  machine poses the players' cars a little differently, and the AI reacts to them.
- **States.** The host sends each CPU car's state 30 times a second (half of them each step), with no pad frames
  and control source 1, so the prediction shadow is the race's AI driving the car with its overrides
  (`exact_shadow`, configuration 3). A CPU state is 92 bytes.
- **Contacts.** The host reports its CPU cars' hits on players' cars like its own car's (`RemoteHit::from`;
  `Contact` from the CPU car's id). A player's machine reports its hits on a CPU car to the host, which applies one
  only when it saw no contact between that CPU car and that player's car within 0.2 s
  (`last_contact_between`, `apply_opponent_impulse`). A contact any machine reports also counts as contact for
  the plausibility checks of that car.
- **Finishes.** The host sends each CPU car's finish (`Finish` with its id); a finished CPU car is a ghost on
  the host as everywhere else. The results name a CPU car by its car.
- **Plausibility** runs on CPU cars too; a warning about one is only logged (it would be the host's own fault).

Measured (`net_cpu_cars_race`, US 1.10, Trial Mountain, two players and four CPU cars of mixed skill on the
race's AI, 100 ms each way, 5 % of states lost): CPU cars posed 2.2 cm rms, 0.62 m at worst; no warnings; the
race order the same on both machines at every step; every finish the same on both. Two instances on one Mac,
three Hard CPU cars, one lap: the same finish times on both, about 3,300 states per CPU car, no warnings.

Not done:
- The lapped rule ghosts a pair of cars, but the ghost flag is per car: on the host a CPU car and a player's car
  that are a lap apart still touch when neither is lapped against the host's own car.
- CPU cars touch a player's car somewhat more often than a car run on the same machine (measured over 40
  races with a slow car in their way): on the host the player's car does not give way at once, its own machine
  answers the hit.

## The lobby and a game's side (`src/app/online_lobby.*`)

`OnlineLobby` (`src/app/online_lobby.*`) owns the connection page, text entry, session events and lobby layout.
The session header holds the code or address, readiness and the main action. The grid shows each player's
vehicle, paint, status and link. A fixed viewport keeps the course and vehicle shortcuts, CPU controls and
**Remove player** in place as players come and go. The game supplies its palette, preview renderers and rows.
Controller and desktop show race rules and personal settings together. Touch uses two tabs and keeps separate
step buttons. `gt3r_tests` exercises the shared UI without building a game's app (`tests/test_online_lobby.cpp`).

A game's screen derives from it and fills in its side (virtuals in `online_lobby.h`):

- the app's config, its window and keyboard, leaving the screen, and the update window;
- the start page's rows of its own (GT3: ASM and TCS);
- the local network's lobbies it lists and answers for (`lan`, "Finding a lobby on the LAN");
- its courses (`set_courses`), its course page, and what a guest sees of the host's settings (default: the session's);
- the ids of its rows by panel (`lobby_layout`: under the grid, after Ghost cars in RACE RULES, YOUR CAR), each row's
  text (`lobby_row`), its action (`row_action`) and anything drawn on it (the paint chip);
- each player's car on the grid, and rows after the players (GT3: the CPU cars);
- readiness and the start: by default the session's own (`Session::set_ready`, `all_ready`, `load`); a game whose lobby
  keeps readiness elsewhere answers `my_ready`, `player_ready`, `everyone_ready`, `start` itself;
- why the host may not start, why our car may not race here, why this machine cannot race the lobby;
- its own pages (page numbers from `kFirstSidePage`) and a window over the pages (GT3: a download asked for);
- the race on `Load` (or `begin_race` for a race that comes another way), and the way back.

`online_lobby_pages.cpp` holds the pages every game has alike, as plain data in and the player's choice out: a page of
rows with values and notes (the race rules, the allowed tires), a list to choose from (the car's settings), the CPU cars'
page, the question before a download and its progress. The side gives the rows and does what they ask.

`src/app/screen_online.cpp` is GT3's side: its car list, rules, tires, settings, CPU cars, mod and livery downloads,
pickers and the `GT3R_ONLINE` script. `menu_widgets.*` holds the small pieces both draw with (footer buttons, value
arrows, hover, paint chips).

## Finding a lobby on the LAN (`src/net/discovery.*`)

While the start page is open it lists up to three lobbies of the local network under the relay server: "Join Anna's
lobby", with the players in it and the most it holds ("2 of 16", and ", racing" during a race). Cross joins one by its
address. Only lobbies of the same disc id are listed. Relay sessions never appear in LAN discovery.

- A session hosted by address answers on the first free UDP port of 47644 .. 47647, for as long as it is open.
- The start page asks once a second: a 10-byte question to each of those four ports on 127.0.0.1 and on every network's
  broadcast address. An answer names the host, the disc id, the session's port, the players and whether it races. A lobby
  not heard from for 4 s leaves the list.
- Nothing is sent but the answer to a question, and nothing to a relay server.
- Each game has its own first four bytes and its own ports (`DiscoveryWire`; GT3 `GT3L`), so two games on this engine
  do not hear each other.
- A scripted run (`GT3R_ONLINE`) asks and answers on 127.0.0.1 only.

The cursor stays on its row when a lobby comes or goes above it. The rows stand closer together when the page is full.

## Community Servers

[Operator setup and smoke test](../../tools/gt3r-relay/README.md). A custom server selected under Relay server
is saved in `[online] server`. The repeated `server` entries in `[community_servers]` keep the other addresses.
Only the selected custom address is queried. The official address and None skip browsing entirely.

With `--community NAME`, Registered advertises support for listing. A host can opt in for that session.
Publish carries a monotonically increasing revision to order refreshes and withdrawals. The relay checks the
host endpoint, session code and token. It assigns an independent random listing id. Empty courses withdraw.
A host refreshes every four seconds while joinable. The relay ignores entries after 15 seconds and removes the
index when a session ends. Browse uses the relay cookie and rate limits. Each request scans at most 128
entries and returns a single datagram, filtered by game, protocol, release line and disc group. The result carries
a cursor for the next page. JoinPublic exchanges a listing id for the usual rendezvous, with the nonce used
for relay fallback. Browsers receive neither private invite codes nor player endpoints in directory replies.

### Managed communities

With `--rules`, the relay advertises `kModerated` in its challenge and adds `kNoMods` for a stock server.
On a managed server, Register, Lookup and JoinPublic carry a signed profile after the game tag (empty for
GT3). Browse also requires proof when the challenge advertises approval or invitation membership.
Older clients can still use unmanaged servers.

The profile includes a version marker, the active-mod and application flags, the public key, a fresh
random salt and an optional invitation label and proof. Monocypher EdDSA signs the entire request,
including the address-bound cookie, game, action and target. The relay limits verification work and
tracks accepted request digests until the cookie expires. The numeric player ID is the little-endian
eight-byte BLAKE2b digest of the verified public key. This authenticates the key. The mod flag remains
a client declaration. Forwarded game traffic uses the existing protocol.

A locked Directory response advertises the policy with no race entries. Only an explicit Browse
application logs a request or redeems a ticket. The invitation label is the 16-byte BLAKE2b digest of the
ten uppercase ASCII letters and digits (alphabet `23456789ABCDEFGHJKLMNPQRSTUVWXYZ`). A keyed BLAKE2b proof covers the packet through the label, including
the applicant's public key. The code stays off the wire. Claims persist across restarts.
Directory flags advertise `kLink` on relays with membership storage. Link carries an issue or redeem
action, a temporary public key, the game tag and the usual signed admission profile. The client
generates 20 random base32 characters and uses BLAKE2b to turn the code into an ephemeral signing
seed. A second signature covers the entire device-signed request. Both endpoints prove possession
of the code without transmitting the code itself. LinkResult echoes the action and temporary public
key. A retry from the same device can receive a lost acknowledgement. Another key cannot use the
spent offer. The relay keeps at most 1,024 offers for five minutes and records up to 32,768 links in
the membership directory. A linked key resolves to the original player number before admission,
roster and moderation checks.

An optional `games` list selects GT3 (untagged), GT4 (`gt4r`) and TT (`ttr`). Admission, linking
and directory requests check the selected games. On reload the relay removes sessions for disabled
games. Version queries are independent of the selection.

See the [operator guide](../../tools/gt3r-relay/README.md#choose-who-can-race) for recovery and policy changes.

The host includes seat numbers and join nonces in its keepalives so the relay can associate a report
with a participant even when peers connect directly. Report carries a target seat and category.
ReportResult acknowledges the outcome. Remove identifies the session by token and the guest by
join nonce. The relay drops affected forwarding paths and the host disconnects the guest.

## Join links (`src/net/join_link.*`)

A link opens the game in Online battle joining a session, as `--join <code>` or a Join from Discord does:

    gt3r://join/ABCD-2345                                  the session, through the player's own relay server
    gt3r://join/ABCD-2345?server=relay.example.org:7650    through this relay server for this session only

The code is read as typed in the lobby (case, dashes and spaces ignored); `server` takes only the characters of a host
name, an address and a port, `%XX` escapes decoded. A game sets its own scheme and port with `net::set_join_link_config`
before it reads the command line (GT3: `gt3r`, 47629).

- **Registering.** On a desktop run (not `--shot`), the game registers the scheme for this user each start, as it does
  `discord-<application id>` for Discord (`platform::discord::register_url_scheme`). Windows: the key
  `HKEY_CURRENT_USER\Software\Classes\gt3r` running `"<exe>" "%1"`. Linux: `gt3r-join.desktop` in
  `~/.local/share/applications` (`Exec=<exe> %u`; the AppImage's own file, or `flatpak run <id>`, when packaged so),
  made the handler with `xdg-mime` (and `update-desktop-database`, as the desktop portal's "Open with" lists only
  registered handlers). macOS: the bundle's `Info.plist` (`CFBundleURLTypes`). Android: an intent filter on `GT3Activity`
  (`gt3r://join/...`; not the Quest build).
- **Starting.** Windows and Linux start the game with the link as its argument, read like `--join` (`read_launch_session`).
  macOS gives the link to the running copy, or to the one it starts, as an Apple event that SDL passes on as
  `SDL_EVENT_DROP_FILE`; the app hands it to the inbox below instead of opening it as a disc.
  Android opens the link in the one game activity, at launch or while it runs; `GT3Activity` keeps it (SDL would pass its
  path on as a dropped file) and `Presence::frame` asks for it twice a second (`takeJoinLink`) and hands it to the inbox.
- **One copy.** A copy started with a link first offers it to a running copy: one datagram to `127.0.0.1:<port>`,
  `"<scheme> join-link\n<link>"`, answered `OK` (`hand_over_join_link`). When it is taken, the new copy ends before it
  opens a window. With the port free no copy is running and the new one starts at once; with it taken the new copy
  waits up to 5 s for the answer, as a copy busy loading answers late. The running copy listens on that port, bound to
  127.0.0.1 only (`JoinLinkInbox`), answers every frame, and opens the link as a Join from Discord: from the menus, or
  in the lobby, asking first when it is in another session. A link whose `server` is not the player's own relay server
  (the port `47631` understood) also asks first, naming that server, since anybody can write a link and the server
  sees the addresses of those who connect; a link without `server`, or with the player's own, joins at once. A link
  only names a session to join, and only programs on this computer can reach the port.

Discord's link buttons open only `https://` addresses, so a bot or a web page links to a small page on a web site that
forwards to the game's link (for example `https://example.org/join/gt3r/ABCD-2345` -> `gt3r://join/ABCD-2345`).
On Android the page should use Chrome's `intent://join/ABCD-2345#Intent;scheme=gt3r;end`
form, as Chrome opens a custom scheme only from a tap.

## Pickers

The shared course page lives in `src/app/course_pages.*` and takes a `CourseSide`.
The car page (`lobby_pickers.*`) and CPU grid (`opponent_grid.*`) use `PickerSide`.
GT3 provides their pictures, paints, names, facts and sounds in `online_pickers.*`.

The lobby keeps one active row. Up and Down skip headings and disabled
rows. The host opens **Course** with Cross. Square opens **Change car**
when editing is allowed. Start focuses **Ready** or **Start race** and
Cross confirms through the normal readiness checks. L2 and R2 page a
long grid independently of the selected setting. The preview shortcuts
reuse the actions and locks of the corresponding rows.

In either picker, L2 or F opens **Find**. Accepting the edit updates only
the result list. R2 clears it. The page retains the source index for each
result so confirming a filtered row chooses the correct car or course.
Up and Down browse, L1 and R1 jump ten in lists, and Cross accepts.
Triangle cancels the course or goes back one level in **Change car**.

- Quick race, custom races, editors, the lobby and CPU car selection
  open the same index. It highlights the current maker or class and
  shows the equipped car and paint above the list. Empty slots have
  no current car. An event with a random color shows **Random paint**.
- Opening a group shows its models. Left and Right change paint and
  Start opens the paint list. For one model with several paints the
  list shows paints immediately. Back from models or paints returns
  to the index. Back on the index cancels. Cross on a model or paint
  row confirms the choice and returns directly to the caller.
  The header, right-click, Escape and Triangle use the same Back action.
- The car picker can group by maker or class. Switch with L1 or R1, or choose
  **Makers** or **Classes** in the header.
- Makers: each maker under its name, in the order of GT Mode's dealer regions (`cd/cd` ->
  `cd/cd_<region>` in gt_mode.mbl; each `dealer<n>` item links `cd/cd_<region>_<maker>`, its
  layer holds the maker's `logo<n>`); the garage first, makers without a dealer last. Groups
  are keyed by the maker name without spaces (the database has "CHEVROLET" two ways).
  Every disc and mod car, as the database builds it.
- Classes: the arcade's class page (`ar/select_class`): Class C, B, A, S and rally cars
  with its `class_<x>_logo` art, then the garage (the page's `home_garage`). Every car is
  on one, each car once (`game::car_class`):
  - **The class lists' cars** (gcf tag 14), also the ones arcade mode keeps locked (its
    unlock levels do not apply online); only labels this disc's region lacks are left out
    (NTSC-U: the two Vauxhalls). They race as arcade cars ("Cars" above). On NTSC-U the
    lists hold 66 cars: C 11, B 11, A 14, S 20, rally 10. Mod cars with an `[arcade]`
    class are in theirs (and under their makers).
  - **Every other car** (178 of the 244) is classed as GT3 classes a garage car in Single
    Race (docs/behaviour/gt_mode.md §16.1, `data::class_by_weight`): on a road course by
    its weight per power (the spec's mass less 120 kg over its computed power: below 3.0
    kg/PS S, 5.0 A, 6.3 B, else C), on a dirt course a rally car. The stock car of a
    listed arcade car is on the class page as that arcade car only (and under its maker
    as itself, with its weight's class).
  - On NTSC-U a road course gives C 41, B 51, A 89 and S 53 cars, and the 10 rally cars; a
    dirt course 188 rally cars. The weight rule puts 52 of the 56 listed road cars in
    their own list's class; the misses sit near a boundary (the Silvia Spec R Aero, 4.96
    kg/PS, is listed in B).
  - The car page's specs give each car's class ("Class A, 4.6 kg/PS").
- **Eligible** (Square) limits both views to cars allowed by the room. Empty
  groups disappear. The lobby remembers the grouping and filter in `[online]`
  under `car_page` and `car_page_filter`.
- Open a group to browse its models. The detail pane shows the selected car,
  its paint and its specifications. The chooser reports restrictions before
  the player returns to the room.
- The course picker lists courses alongside the selected layout's still,
  map, logo and distance. Missing artwork leaves the list usable.

**Pointer controls.** The lobby accepts touch, mouse and the VR controller's
pointer. Tap a row to open it or use its step buttons. Drag lists vertically.
**Use car** or **Use course** accepts the selection. **Back** returns to the previous
page. Hosts can edit the grid and rules. **Copy** copies the session code.

Text fields for name, code, address and relay server accept a hardware keyboard.
The on-screen keyboard in `app/text_keyboard.h` keeps the field visible on a
phone or in a headset. Tap its keys or use the directional controls to move
between them. Prompts follow the active input.

**Download prompts** offer Download and Skip for cars, wheels and liveries. A course offers Download and Leave lobby.

Scripted screenshots: `GT3R_ONLINE="host,page=cars|makers|classes|courses|rules,..."`
opens a page; `class=B`, `category=production|race`, `drive=FR`, `aspiration=na|turbo`,
`maxps=300`, `stock=1` and `mods=0` set the host's rules. `GT3R_POINTER_SCRIPT` clicks
through the pages (docs/dev/PLATFORMS.md "Pointer scripts").

## Download limits

Courses, cars, wheels and liveries each have a **128 MiB** limit on the complete serialized
package, including headers. A transfer through the relay is limited to **32 MiB**.
Joining by code can give a direct connection. Each guest in a lobby can have a different limit.

`Session::package_limit(owner)` checks the guest's link to the host and the owner's link to
the host (bit 2 of each player's Roster flags). Player transfers go through the host,
even when players have a direct link for race data. The sender checks the actual outgoing link
before queuing chunks, and the receiver checks the incoming link and advertised size before
allocating the download buffer. A relayed guest can confirm a matching installed course of
any supported size. A guest can also use GameBanana for a larger package with a known source.
Without one, the guest must install an oversized course locally or connect directly. The lobby
skips optional packages that have no available route.

## GameBanana downloads

GT3 sends an optional reliable `PackageSources` message before announcing a change to the
available sources for a car or course. Each player can advertise up to five packages, one
course for the host, one car, one livery and two wheels. The sender ID is followed by
the package hashes, each paired with the numeric submission and file IDs from the original
download. The host checks the sender ID, forwards the list and sends current lists to new
guests before their settings and car records. An empty list clears previous hints. Older
games ignore this message. The ordinary player transfer works without it.

Choosing GameBanana fetches the original file from GT3's catalog. The game stages the
whole ZIP on a worker and can reuse it for the next prompt. Only packages matching the
advertised size and SHA-256 go into the session cache. The usual checks and installers
handle both routes. A different or unavailable file offers player fallback when possible.
Automatic livery downloads use the player transfer. A GameBanana request always needs
a choice in the menu.

Successful lobby installs record the submission and file IDs under
`gamebanana/26834/multiplayer/`, separate from the browser's whole-pack receipts.
The record includes the local package hash after installation, since a car's or wheel's
images may have been re-encoded. An edited package no longer advertises that receipt.

## Mod courses

Both games advertise the selected mod course in the host's Settings, independently of the
mod car rule. Every Settings message includes a one-byte mod course flag. When set, the
next fields carry the SHA-256 of the package (a string), its byte count
(u32) and its display name (a string). A guest with a matching course confirms it without
downloading. Otherwise the player can download it or leave the lobby. A local
conflict or a failed check closes the connection with a reason. `GT3R_ONLINE` scripts can
answer the prompt with `accept=1`.

`game/course_package.*` uses the car package transport. The blob starts
with three strings (`GTCRS1`, the label and the road digest), then the normalized course INI
and its files in reference order, each prefixed with a u32 byte count. Named disc sources
remain labels. For local sources the host converts glTF, takes only the slots a part uses
and re-encodes pictures. The PNG bytes count toward both the package size and its hash.
`encode_course_png` writes RGBA rows with filter 0 and zlib 1.3.1 at level 6, matching
existing standard-zlib packages even on machines with zlib-ng. The receiver checks the
same encoding before installing those bytes. An older build with a different deflater
may need an update. The receiver assigns the paths under `inputs/` and `courses/` and
builds the recipe in memory. GT3 checks the road, grid and scenery (`game/gt3_course_package.cpp`).
GT4 also packages the separate driver data with a local base or road and includes its digest.
GT4's menu fields in `[course]`, `[menu]` and `[pictures]` travel with the recipe. Picture names
are assigned by section and key, so the download keeps both an override and its fallback.
The downloaded mod lives in `mods/dl-<first 12 hash digits>/`.

After the rescan, the guest checks that the mounted course produces the advertised package
and sends **CourseReady** (24, the hash). The host waits for every guest, including late
joiners, before Load. Switching the mod course cancels a pending race start, stops sending
the old course and clears confirmations. Protocol 8 requires this check on every client.

## Bulk channel

Packages (courses, cars, wheels, liveries) travel beside the reliable channel, never in it, so a lobby
message does not wait for one (`src/net/bulk.*`; the session sends and receives for it).

**Wire.** Protocol 8, all in unreliable messages between a guest and the host:

| Message | Body |
|---|---|
| PkgRequest (18, reliable) | string SHA-256, u8 owner, u32 request number (1 and up, the asking game's own count) |
| Piece (43) | u32 piece number, u32 mark, u32 request number, u32 package size, u32 offset, up to 1056 bytes |
| Acknowledgment (44) | u32 next piece expected, u32 mark, u16 time held in 0.1 ms, then a bitmap: bit k is piece next + k |

- Message 41 is not free: a game built on this engine uses it for its own race messages (TT Revisited).
- Pieces are numbered from 0 per connection and direction, across packages. The receiver keeps up to 512
  from the next expected one, and hands them over in order. Pieces of a request it gave up are skipped.
- A piece sent again keeps its number and gets a new mark. An acknowledgment (at most one a poll) returns the
  mark of the newest piece that arrived.
- **Older games** send no request number and ignore ours. Whenever either side is one, the package
  goes as PkgChunk messages on the reliable channel: 1000 bytes each, at most 24 unacknowledged.
- The datagram with a piece is exactly as large as one with a PkgChunk, so a path that carries one carries the other.

**Pace.** The sender keeps a window (23 to 512 pieces on their way, 23 at first) and spreads it over the round trip.
- 23 pieces are as many bytes as the 24 chunks on the reliable channel. The window is never smaller, whatever the
  network does, so a transfer is never held back more than on that channel.
- It widens the window by a quarter each time it has seen the effect of the last one, until the round trip is
  5 ms (plus the link's jitter) over the shortest of the connection: that is a queue on the way. Then it
  shrinks the window by what is queued, and widens it by a few pieces at a time. After 5 s without a queue it
  widens by a quarter again.
- If the path itself gets longer, or another upload keeps the line full, that looks like a queue too: the window
  stays at 23 pieces.
- Loss alone does not slow it, up to 12 % of 200 pieces. More is a full link with a short queue: the window
  shrinks by 30 %.
- Transfers a host sends at once split the growth, and one slower than their average bears twice the queue before it
  gives way, so they even out. They take turns at going first in each poll.
- With no acknowledgment for 1.5 round trips and a little more, it starts over with 23 pieces, then waits up to a second
  between attempts. A link that comes back within the 8 s time-out resumes where it was.
- If no piece gets through for 4 s although the other side is heard, the sender leaves the bulk channel: what is missing,
  and every later package of that connection, goes as PkgChunk messages. The receiver takes them for the same request.
- All transfers together send at most 256 pieces in one poll.

**What it never does.**
- *Hold up the lobby:* each poll sends everyone's reliable messages, states and pings first.
- *Run during a race:* from Load until the lobby returns, no piece is sent. The transfer goes on afterwards.
- *Exceed the relay's lobby channel limit* (32,000 bytes/s, "Abuse protection" below): on a relayed connection
  every datagram counts towards 30,000 bytes/s, and pieces only use what the lobby's messages leave.

**Hostile peers.** A sender holds at most 512 pieces per connection as references to the package, a receiver
at most 512 pieces of 1056 bytes. An acknowledgment counts only with the mark of a piece on its way. Marks are
32 bits of a keyed SipHash, so someone who does not receive the pieces (a forged address) cannot acknowledge them,
and draws 23 pieces about once a second. The receiver may subtract at most 50 ms of holding time,
so it cannot hide a long queue. A peer with 2048 unacknowledged reliable messages is dropped, and a host
fetches at most 256 packages for guests at once.

**Measured** on a simulated network (60 polls a second, a 100 ms queue in the host's uplink; medians). "Chunks" is
the reliable channel, which older games get. The lobby message is the average time a message of the host takes
to reach a guest during the transfer.

| Transfer | Chunks | Bulk channel | Lobby message, chunks | Lobby message, bulk |
|---|---|---|---|---|
| 32 MB, 50 Mbit/s, 50 ms round trip | 96.8 s | 12.0 s | 37 ms | 39 ms |
| 32 MB, 50 Mbit/s, 150 ms | 250.7 s | 16.0 s | 88 ms | 88 ms |
| 32 MB, 50 Mbit/s, 150 ms, 2 % lost | 333.9 s | 25.4 s | 162 ms | 92 ms |
| 2 MB, 2 Mbit/s, 40 ms | 10.0 s | 9.0 s | 94 ms | 82 ms |
| 8 MB to each of five guests, 10 Mbit/s, 50 ms | 40.0 s | 36.2 s | 80 ms | 68 ms |
| 8 MB beside another upload, 10 Mbit/s, 50 ms | 58.4 s | 53.0 s | 132 ms | 124 ms |
| 0.5 MB through the relay, 50 ms | 36.5 s | 18.6 s | 1231 ms | 37 ms |

Tests: `net_bulk_*` (rates, loss, reordering, slow links, five guests on one uplink, outages, older games,
the relay's limits, races, players leaving, another upload on the line, pieces that never get through, random
networks against the reliable channel, forged, malformed and random messages); fuzz `bulk`.

## Mod cars

A mod car is shared as a **package** (`src/game/mod_package.*`). That is its
`cars/<label>.ini` plus the files it references (glTF body, pictures, tire picture), with
mod-relative paths, as one blob whose SHA-256 is its identity. The owner's
lobby builds and validates its own package when the car is chosen (a car
that would not pass is shown to the others as a stand-in, with a note to its
owner).

**What is offered.** Only a mod car (`cars/<label>.ini`) has a package. A disc
car never travels as one, whatever disc it comes from: a garage car from a disc
this machine does not have is "not on this disc", with nothing to download. Nor
does a car exported from a disc (docs/MODDING.md "Exporting cars"): its files are that disc's, so
it has no package: its owner is told so, and the others see a stand-in, as for any car that cannot
be shared. A
package holds only the mod's own files, and the mod is built over its donor
car from the receiver's disc, so the descriptor names the donor
(`data::ModCar::donor`) and the lobby offers the download only when the donor
is a disc car here (`game::mod_download_offered`, tested in
`net_car_garage_mod_car`):
- donor here: the download is offered;
- donor not here: the car is "not on this disc", and nothing is offered;
- donor not known: nothing is offered, and the
  car races as a stand-in.

**Download.** When the lobby allows mod cars and another player races one this
machine lacks, over a donor it has, the lobby asks once per package: "Download it? It is checked,
then added to your mods" (Cross / Circle; Circle = a stand-in car). This holds
for mod cars chosen from the car list, an arcade class or the player's GT Mode
garage ("Cars" above).
- The request goes to the host, which serves the package if it has it, or
  fetches it from the owner, verifies it, and keeps a copy for the next player.
  If the host accepts during or after forwarding, the installer and the send
  queue share the same verified bytes.
- The bytes travel on the bulk channel (above), only in the lobby. Once a player
  accepts a car download, Ready and Start wait for it while that car is on the grid.
- When the owner leaves before the host has it all, the download fails for everyone
  waiting for it.
- Before offering its own car, a machine builds and validates the package as
  a receiver would (`build_mod_package`, then `validate_mod_package`); a car
  that fails is not shared and the lobby says why (for example "[model]
  tire_rear tires/rear.png: not a PNG of at most 2048 x 2048", or two names
  that differ only in capitals), while the car still drives on its own copy.
- On arrival: hash check, `parse_mod_package` and `validate_mod_package`
  against this machine's database. Then `install_mod_package` writes
  `mods/dl-<12 hash digits>/` (mod.ini with priority −100, so the user's own
  mods win), and the lobby rescans mods and reloads its car list. The race
  screen loads its own database, so the car is there with its real body,
  rim and physics.
- Opponents (online players and the AI alike) now draw a mod car's own body
  (`body_mod_for_car`), as the player's car always did.
- The installed pictures and body are our own encoding of what was sent, never
  the sender's bytes (each PNG decoded and encoded again; the body's images
  likewise by `reencode_glb_images`, other images a white 1x1 PNG as the loader
  draws them, the sender's image bytes zeroed). Tests: `net_glb_images_reencoded`,
  `net_mod_package_validation_disc`; fuzz `glb`, `json`.

**Validation** (everything checked before anything is written or loaded):
- **Structure:** magic and up to 11 files. The definition can be up to 64 KiB. Each of the
  three dealer pictures and three tire pictures can be up to 4 MiB. Up to four GLB bodies
  share the remaining space in the package.
- **Paths:** plain relative (letters, digits, `. _ -`, at most 3 levels, no
  `..`, absolute or hidden parts, no duplicates even by case).
- **Allowed files:** exactly one `cars/<label>.ini`, otherwise only `.glb`
  and `.png`. A package can never replace a game file.
- **The definition:** it parses and names the advertised label, and its donor
  is on this disc. Its values are in plausible ranges: weight 300–5000 kg,
  dimensions, power up to 1500 kW, torque up to 3000 N·m, rpm, gear ratios
  0.2–20 (EV reductions are ~9), aero, grip 50–150 %, at most 64 raw pokes
  (whose offsets `add_mod_car` already bounds-checks).
- **References:** the files it references are exactly the package's other
  files, no two of them differing only in capitals. A `[model] tire` beside
  both `tire_front` and `tire_rear` is drawn by no tire, so it neither travels
  nor counts.
- **Older games** read neither `tire_front` nor `tire_rear`: a package with
  either picture is one whose files they find the definition does not
  reference, so they refuse it and their players see a substitute car. A car
  without them builds the same package as before, with the same hash.
- **Content:** PNGs at most 2048 × 2048, checked from the header before
  decoding, then decoded. The GLB must load, with embedded textures at most
  2048 × 2048 and at most 500,000 vertices.
- **Hardened readers:**
  - glTF sizes, offsets and counts are range-checked (a huge accessor count
    used to overflow the bounds check);
  - out-of-range JSON numbers no longer convert to `int` (undefined
    behaviour);
  - `decode_png` takes a size cap.
- **Real cars must pass:** `GT3R_MODS_DIR=<mods folder>` runs the
  `net_mod_packages_of_installed_mods` test, which builds and validates every
  installed mod car. The EV pack: all 5 pass, 0.3–4.5 MB each.

## Mod wheels

A car on a mod wheel (docs/MODDING.md "Adding wheels": a garage car's fitted wheel, or a mod
car's own `[model] wheel`) shares the wheel as a mod car is shared: a **package**
(`src/game/wheel_package.*`) whose SHA-256 is its identity, offered, requested and served
through the host with the same calls (`offer_package` / `request_package` / `take_package`).

- **Protocol 8.** Before the digest, `CarInfo` carries a count (u8, zero to two) and each
  wheel's label, package hash and size (u32). A new car record replaces all previous offers.
  Late joiners receive the same record.
- **Selection.** A fitted wheel overrides both axles. Otherwise each axle offers its mod rim,
  front first. The car definition and equipment still determine which rim goes where.
  The receiver groups missing rims with the same download options and checks each separately.
- **The package:** `wheels/<label>.ini` written afresh (label, brand, rims, tile, sale, the
  maker's logo and shape) and the files it names. The shared format carries the race and
  menu rims, optional turning rim and two `.png` pictures, up to 6 files in all.
  A rim that is the disc's own (`disc:<wheel>`) travels as
  its name only, and the receiver's disc must have it.
- **Validation** (before anything is written): the structure as a car package's
  (`safe_package_path`, per-type caps, exactly one definition); the definition parses and names
  the advertised label, which is no wheel of this disc, its shape is within range and its disc
  rims are on this disc; the files it names are exactly the
  package's others; rims and pictures pass `check_package_contents` (the car packages' checks:
  PNGs and GLB textures at most 2048 × 2048, at most 500,000 vertices).
- **Download.** When the lobby allows mods, each accepted wheel installs as a car package does
  (`install_mod_package`: `mods/dl-<12 hash digits>/`, priority −100, every rim and picture our
  own encoding), so the wheel is then at this machine's wheel shop too.
- **In the race** every other player's garage car wears its fitted wheel (`net_.wheel`; before,
  others' cars always showed their own wheels), a mod wheel's when it is installed here.
- Tests include `mod_wheel_package`, `net_online_car_wheel_wire` and `net_car_info_carries_wheels`.
  Measured on localhost: a garage R34 on a mod wheel (an 87 KB package) hosted, the joiner
  without the mod accepted it, installed it and raced the R34 on it.

## Fuzzing

`tests/fuzz/fuzz.cpp` has a fuzz target for every reader that sees untrusted
bytes:
- **Mod car files:** `png`, `glb`, `json`, `mod_ini`, `package`.
- **Network input:** `snapshot`, `online_car`, `bulk` (pieces and acknowledgments), `rendezvous` (including
  VersionInfo and Error(UpdateRequired)), `relay_server` (datagrams into a
  `RelayServer` with min_online set, optionally with a valid cookie filled
  in; VersionQuery included), `versions` (version strings and the relay's
  versions file).

Build it in a separate tree with sanitizers:

```bash
cmake -S . -B build-fuzz -DGT3R_FUZZ=ON -DGT3R_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all" \
      -DCMAKE_C_FLAGS="-fsanitize=address,undefined"
cmake --build build-fuzz --target gt3r_fuzz
build-fuzz/gt3r_fuzz all 60      # every target for 60 s (built-in mutation fuzzer, works with Apple clang)
```

- **Built-in fuzzer:** it mutates valid seeds (bit flips, interesting
  integers, truncation, splices, huge numbers in text). The current input is
  kept in `fuzz-last-input.bin`, so a sanitizer report can be replayed with
  `gt3r_fuzz <target> 0 fuzz-last-input.bin`.
- **libFuzzer (coverage guided):** on Linux, add `-DGT3R_LIBFUZZER=ON` and
  set `GT3R_FUZZ_TARGET=<target>`. Apple's clang does not ship libFuzzer.

First results (Apple clang, ASan + UBSan, built-in fuzzer):
- **Found and fixed:** the car definition parser converted numbers like
  `2.4e12` to `int` (undefined behaviour). Numbers are now limited to ±1e9 and
  must be finite.
- **Clean:** every target then ran 0.5–1.2 M inputs (30–40 s each) without a
  sanitizer report. That includes the glTF reader after its hardening.

## Feel and fairness

### Physics-based prediction
Each remote car has a **shadow**: a one-car exact race of that car (its equipment, its
entry flags and grid slot) on our course (`race::exact_shadow`; no laps to finish, no
tyre effects; with the owner's autopilot, configuration 3, the race's AI drives it too).
On each state the shadow is synced (`race::sync_motion`, `RemoteCar::receive`):
- **Set from the state:** position, velocity, attitude and its rates, engine speed,
  steering command, axle and wheel speeds, suspension, gear and clutch state (then the
  body axes and hub offsets from the attitude); the pedal style; the driver kind (the AI
  driving it on after its finish); the start countdown from the owner's clock.
- **Kept:** the rest of its record (tyre and brake heat, wear, turbo, the driveline's
  locks, the AI driver's plan, filters).

It then catches up to "now" with the owner's newest pad frame (at most 0.25 s) and steps
once per step after that. Corrections are blended over 0.1 s. `GT3R_NET_PREDICT=dead`
keeps the synced record moving along its velocity instead (dead reckoning). The step
never throws; a shadow whose step fails anyway (out of memory) falls back to dead reckoning.

Measured on Trial Mountain, two machines in one process, states through the wire format
(`net_exact_prediction_beats_dead_reckoning`: 40 s of a line-following driver with a
steering weave; `net_exact_duel`: a whole lap):

| latency | dead reckoning rms / max | exact shadow rms / max |
|---|---|---|
| 17 ms (both cars on the race's AI) | | 0.1 cm / 7 cm |
| one step ahead, two laps on the race's AI, 18 / 21 contacts | | 0.0 cm / 2 cm |
| 100 ms | 6.4 cm / 13 cm | 1.9 cm / 7 cm |
| 150 ms | 12.3 cm / 25 cm | 4.5 cm / 17 cm |
| 100 ms, a whole lap | | 1.8 cm / 81 cm |

The worst moments are the latency window right after the driver changes input (the
shadow still applies the old one), the known trade of input-based prediction. A shadow
step costs 12.5 µs (M-series), so 5 remote cars catching up 6 steps each is 0.44 ms per
frame (`net_exact_shadow_cost`).

### Contacts
A hit our machine sees between our car and a remote car (the collision step's car
responses, `ExactRace::car_contacts`) goes to that car's owner (`Contact`: point and the
impulse the remote car felt, course frame). It travels over the direct link, or through
the host. The owner applies it to its car's record (`ExactRace::apply_impulse`: the
velocity by J / m, the yaw rate by (r × J) / (10 I_z), as the collision step's response
does) only when its own machine saw no contact with us within 0.2 s and the car is not a
ghost to it. Impulses are capped at 60,000 N·s.

In fields over six, a car enters the pit ghost zone with all four wheels on marked pavement or
on the stop line. It stays protected until its last wheel leaves and its outline is clear. The
owner sends the zone state to cover gaps in local ground queries, including dead reckoning.
A delayed hit is ignored if either car is protected. The car stays opaque. At a shared box,
the service countdown helps choose which overlapping car to show.

### Ghosting
A remote car is a ghost (drawn at 50 %, no contact) when:
- its round trip is above the lobby's limit;
- it is within the first 3 s after the start signal;
- it is lapping us or being lapped (race distances more than 0.9 laps apart).

### Lobby car rules
The lobby's **Car rules** row sums them up ("Class B, FR, at most 300 PS"); Cross opens
the rules page, where the host changes them and the others read them. The page counts
how many of the player's cars are allowed and says why the chosen one is not.
Each rule is "any" by default (`game::CarRules`, `game::car_meets_rules`; tested in
`net_car_rules_disc`, `net_car_rules_arcade_classes`):
- **Mod cars:** allowed (default) or not. A mod car from a GT Mode garage is one too:
  by its package, or, where the car is installed, by this database.
- **Tuned cars:** allowed, or stock cars only. A garage car counts as tuned by GT Mode's
  own entry test (`GtMode::tuned`, GT3's rule): a part other than the stock car's, or a
  part above its first stage, so a factory tuner car is tuned as it comes. Its tires do
  not count (the tires rule decides them), nor do settings: a stock car with its ASM, TCS
  or downforce changed races in a stock lobby.
- **Car settings:** allowed, or stock only: every setting as the car's parts give it
  (`sim::stock_settings`). A garage car tuned in GT Mode's settings menu, or any car whose
  settings were changed in the lobby, breaks it; the lobby's settings page has "Stock
  settings" to go back.
- **Cars:** any, or favorites only: each player's own favorite cars, and garage cars
  always. Select on the car page (or the button above its specs) adds the car to the
  player's favorites or takes it away (`[online] favorite_cars`, in the order added).
  Each player's lobby checks its own car; the host cannot see the others' favorites. The
  CPU cars are not held to it.
- **Tires:** the tire types players may choose ("Tires and settings"), all by default; the
  host ticks them on a page of their own. Every tire type the car races on must be allowed
  ("Racing Soft tires are not allowed"). On a dirt course every car races on dirt tires (GT3
  fits them before the race), so the rule does not apply there. The car page counts a car as
  allowed when it has an allowed set.
- **Class:** one of the arcade's classes C, B, A, S or rally cars: only the cars of that
  class, as the car page's classes give them (every car has one: its list's, else by its
  weight per power, a rally car on dirt). A garage car's class is its weight per power as
  tuned, as GT3 classes it.
- **Type:** production cars, or race and rally cars (car +0xF1, as GT3's events tell
  them apart).
- **Drivetrain:** FF, FR, 4WD, MR or RR (GT3's events' coding), from the car's
  drivetrain part.
- **Aspiration:** NA or turbo (turbo kit record +0x11, as GT3's events read it).
- **Power limit:** off, or 200–700 PS at the crank, from the car's own spec
  (the R34 V-spec rates 336 PS).
- **The course:** as the arcade's class page, the listed road classes' cars are refused
  on dirt courses and the listed rally cars on road courses ("Class S cars are not
  available on dirt courses"). Every other car races anywhere (on dirt as a rally car).
- **Who checks:** each player's lobby refuses Ready for a car that breaks
  them, and drops Ready when the host's rules change under it (a player who chose
  tires the host then disallowed). The host checks every car it can rebuild before the start. A mod car the
  host lacks cannot be checked there; only the mod cars rule applies to it. A garage
  car that is not a legal setup ("Legal setups" above) breaks every lobby's rules.
- **Other players' cars** ("Regional discs" above): a player whose machine cannot race
  another player's car cannot be ready ("Bob's car has no model on this disc"), and drops
  Ready when such a car appears. The host refuses the start for its own view the same way.
  The car's name is red in the player list, the reason beside Ready / Start race.
- **Wire:** the Settings message carries the class, type, drivetrain and aspiration
  after the power limit (an older host's message without them reads as "any"), then the
  tire types and the car settings rule.

### Cheat warnings
The warnings cannot see a car whose descriptor makes it faster: the prediction shadow is
built from the same descriptor, so it agrees with the owner's machine. That case is
stopped in the lobby instead: a garage car's parts and settings must be ones GT Mode can
give it ("Legal setups" above), and the other cars are built from each machine's own disc.

Every machine runs `race::Plausibility` on every remote car:
- **Speed:** above its geared top speed × 1.15 + 4 m/s for 0.5 s.
- **Teleport:** a jump its motion does not explain (more than 6 m).
- **Acceleration:** a speed gain over 2.5 g in both quarters of a half
  second (engines ramp; a shove is one step, and contacts with us are
  excluded).
- **Motion:** physics disagreeing by more than 5 m for 2 s.
- **Finish time:** a claimed finish more than 2 s from when we saw it cross
  the line.

Each kind fires once per car per race and goes to the host (`Flag`). The host
gets an on-screen warning naming who reported it, and a "!" next to the player
in the lobby. The **Remove a player** row lists each player's warnings and
removes them (Cross twice; they are told "removed by the host"). Flag, don't
ban.

False positives:
- The exact duels (`net_exact_duel*`: line drivers, a ram, the race's AI, 0-150 ms
  late, with the exact shadow) raise nothing.
- A 2:50 two-instance race on Trial Mountain through the public relay raised
  nothing.

## Race screen (online mode)

- `src/app/online_race_ui.*` draws the players' names over their cars (within 150 m, fading over the last 40; none over our own car or one
  that left) and the list of the players in race order at the right: place, name, "finished", "out", or "(slow link)" for a car that is a ghost because of
  its round trip. The list shows twelve rows, ours always among them. It takes plain rows, so both games draw the same; GT3's side is `draw_online_field`.

- The step count comes from the wall clock since the synchronised start, not
  the frame accumulator, so a stalled frame catches up instead of leaving the
  car behind everyone's race clock. Snapshot age is then simply local race
  time minus the snapshot's race time. The blend between the last two ticks
  comes from that clock as well (`FixedStep::follow`): blended by frame times,
  above 60 fps every other frame could be drawn half a tick back.
  A state from ahead of our race clock (our
  frames stalled and the steps catch up in a burst, or the other machine runs a step
  early) waits until our race reaches its time, so the car is posed where it was at
  our race time: posed from the newest state instead, a car 50 ms ahead stood up to
  1.5 m off and collided where its owner saw no contact (`net_exact_stalled_machine`).
- The pose is always a step of the shadow's own from the state (a state is synced at
  the coming step's start, never at its end), so its road segment hint and ground come
  with it; a sync also moves the hint (`CourseCollision::road_segment`) and the wheels'
  ground points with the car. With a hint left behind, the race flow counted phantom
  laps for the remote car (its finish seen mid-lap) and the collision step's segment
  filter dropped its contacts (`net_exact_duel_one_step_ahead`).
- Pause opens GT3's race window (CONTINUE / EXIT, "Exit race?") with a note
  that the race goes on. The car keeps running (no input) and the camera keeps
  following it: the race does not stop for anyone. EXIT retires from the race
  (back to the lobby). Select's longer list is Resume, Camera, Gearbox and
  Retire; restart and replays are not offered. There are no respawns, as in GT3: a car
  stays where it is.
- Each player's finish time is the owner's (reliable Finish message). A
  finished car turns into a ghost (no contact). So does a car whose round trip
  to us is above the lobby's ghost threshold. It is drawn at 50 % alpha and
  turns solid again when the round trip drops. The results use player names.
  After the results everyone returns to the lobby (the host's return sends
  Lobby, which ends the race for anyone still in it).
- A car this machine lacks and does not download (or that fails validation) is
  shown as your own car (a stand-in); physics stay the owner's. A remote car whose
  spec this machine refuses is its stock base car; the lobby checks keep both from
  happening to disc, garage and arcade cars.

## Server (`tools/gt3r-relay`)

A small rendezvous / relay server makes internet play work without port
forwarding. The server is `net::RelayServer` (`src/net/relay_server.*`); its
wire format is in `src/net/rendezvous.*`.

- **Session codes.** "Create a session" registers the host and gets an
  8-character code (alphabet without 0/O/1/I/L), shown as `ABCD-EFGH`. Players
  type it under "Join with a code", with or without the dash.
- **Endpoint exchange.** On a join the server sends the client the host's
  addresses (public as the server sees it, plus LAN) and the host the
  client's, with a random join nonce. Both punch with the nonce at once. If
  the client hears the host's acknowledgement it sends Hello straight to it.
- **Relay fallback (as TURN).** After 2.5 s without a direct path, the client
  binds the nonce's relay channel and connects through it. (The host binds
  every announced join right away and releases the binding when the player
  came in directly. A binding is kept only while a connection uses it or a join
  may still come through it: a relayed player who leaves takes its bindings with
  it.) Two players who fail to punch each other bind
  `pair_key(session token, a, b)`. The server only accepts that key with the
  token the host registered. A relayed connection is an ordinary connection
  whose datagrams travel as `"GT3R" + key + datagram` via the server.
- **A lost announcement.** The server tells the host of a join once (Incoming), over UDP. A client that has tried the
  host through the relay for 1 s without hearing a word looks the code up again, which makes a new join with its own
  nonce, and punches with it. The silent connection goes on meanwhile and is kept if the host answers. Otherwise it moves
  to the new join (straight to the host, or after another 2.5 s to the new relay channel) with the same Hello, after a Bye
  on the old channel, so a host that did hear the first Hello has the player once. This repeats until the 8 s time-out of
  the first attempt; a lookup the server refuses is the last one. Each lookup counts towards the server's join limits.
- **Link slots:** a race whose pairs go through the relay reserves them when
  it starts; a full relay queues the lobby ("Link slots and the queue" below).
- **Limits:** see "Abuse protection" below.
- **The host** sends a keepalive every 5 s, which also keeps its NAT mapping
  open. Bindings are refreshed every 20 s.
- **A silent host** (no keepalive for 60 s: its network dropped them) loses its session, and players looking up its
  code hear "no session with that code". The server keeps the expired session's token for 30 minutes
  (`restore_ms`): the host's next keepalive brings the session back with the same code, so players can join again
  without the host making a new lobby. Its link slots and queue place are not kept (asked for anew).
- **The lobby** shows the code in large type for the host to read out. Each
  player's link is shown as *direct*, *relay* (through the server) or *via
  host* (direct-IP sessions only).
- `GT3R_NET_FORCE_RELAY=1` disables punching (as behind a symmetric NAT), for
  testing the relay path.

Direct-IP sessions ("Host by address" / "Join by address") still work with no
server: on a LAN, or with UDP 47630 forwarded. In those sessions the host
relays for pairs that cannot punch.

### Protocol (rendezvous version 3)

The message list is in `src/net/rendezvous.h`. Control datagrams start with
`"GT3S"`, u16 version, u8 type. Relayed data is `"GT3R"`, u64 key, then one
game datagram.

- **Requests** (Register, Keepalive, Lookup, Bind, Unregister, Reserve, Release) carry a u64
  cookie right after the header, then the game's version (u16 major, minor,
  patch), and are zero-padded to 64 bytes. The server drops shorter ones.
- **VersionQuery / VersionInfo** (the update check, "Versions and updates"
  below): the game sends its version and a platform tag, padded to 160 bytes;
  the server answers the latest release, min_online and the release page URL
  (at most 128 characters, so at most 148 bytes).
- **Game tag** (optional, after any request's fields: "Other games on one
  relay" below): another app's id and version. Its own minimum then applies;
  a tagged VersionQuery is padded to 199 bytes and answered with the id too.
- **Cookie.** SipHash-2-4 over (source IP, source port, 30 s time window),
  keyed with a random per-process secret. It is valid for the current and the
  previous window. A request with a missing or stale cookie gets only a
  16-byte Challenge (request type, cookie), and the game resends the request
  with it. The first request of a session costs one extra round trip, and so
  does the first request after the cookie expires (30–60 s). A Keepalive or Bind with the
  previous window's cookie is served and also gets a Challenge with the current one, so a
  host or player that keeps talking always holds a valid cookie. VersionQuery is not
  checked: it creates nothing, and its answer is smaller than it.
- **Slots** (below): Reserve (host: code, token, number of links) is answered
  with Reservation: granted, queued (position, estimated wait in seconds or
  unknown), released, or refused (with a fixed reason). The server also answers
  a Keepalive with Reservation while the session holds or waits for slots, and
  sends one unasked when queued slots are granted. Release frees the slots or
  leaves the queue.
- **Version.** A request with another version gets Error(Version) in the
  requester's own header (the Error layout is unchanged since version 1). It
  is sent only if it is no larger than the request. Older games (versions 1
  and 2) show
  "please update the game to play online" (or a shorter "update the game"
  when the request was short). A newer game talking to an older
  server says "the relay server is out of date", and an older game talking to
  a newer server says "the relay server needs a newer version of the game".
- Version 2 changes: cookies, padding, Challenge, 8-character codes, and link
  slots (Reserve, Reservation, Release).
- Version 3 changes: the game's version in every request, VersionQuery /
  VersionInfo, and Error(UpdateRequired) (code 6: fixed text, then the latest
  version and the release page).
- **Why a new version rather than extending 2.** Nothing public speaks
  version 2. A version 2 request has no version field: its zero padding would
  read as 0.0.0, and long requests none at all. With version 3 every request
  has the field at a fixed place, and version 2 games already get Error(Version),
  which they show as "please update the game to play online": the same
  outcome min_online gives them. Accepting version 2 for a while would have
  needed replies in each requester's header version, which the server does not
  do. So there is no grace window. Deploy the relay together with the first
  version 3 release (the owner's version 2 builds stop playing online until
  updated).

### Link slots and the queue

The relay's capacity is counted in **links**. A link is one relay channel that
carries a race between two players: a player's join channel to the host, or
the channel of a player pair that could not punch. The server carries at most
`--relay-links` (default 1200) racing links at once. Pairs that connect directly
never use one.

- **Only while racing.** Channels are still bound in the lobby (a player who
  cannot reach the host directly has the whole lobby on its join channel), but
  a channel outside a reservation is a *lobby* channel: no slot, and a tight
  rate limit (256 kbit/s each way, 20 Mbit/s for all lobby channels together).
  That carries lobby messages, and mod car downloads at about 30 s per MB.
- **Reservation at the start.** When the host starts the race, it counts the
  links its lobby needs (`Session::relay_links_needed`): players connected to it
  through the relay, plus every pair of players that do not both report a
  direct link. A pair still punching counts; players report a pair through a
  relay channel as relayed. A lobby that needs none loads at once and never
  queues. Otherwise the host sends Reserve and the Load goes out when the slots
  are granted, usually one round trip later.
- **Which channels.** After the grant, each of the session's channels takes a
  slot when it first carries data, up to the granted number, and gets the
  racing flood guard (3 Mbit/s each way: a host forwarding a full 32-car field's
  states to one player, about 2.5 Mbit/s, with room). A
  channel beyond the reservation (a pair that lost its direct link mid-race)
  keeps the lobby rate, which still carries a race link.
- **Release.** The host sends Release when the race ends (back to the lobby).
  The server also frees the slots when the session closes or expires, and when
  the reservation's channels carry nothing for 10 s. A grant the host no longer
  wants (it cancelled, and that Release was lost) is released again when its
  keepalive's answer reports it.
- **Queue.** A Reserve that does not fit queues the lobby, first come first
  served. A smaller request may start ahead of the head only if the head would
  still start within 60 s. That is estimated from the running reservations'
  expected ends (start plus the typical race length: the average slot hold
  time, 4 min until races have measured it). When that is unknown (every race
  that would free enough slots is overdue), smaller requests may go first only
  while the head has waited less than 60 s.
- **Waiting.** A queued host sends its keepalive every 2 s (instead of 5) and
  must keep doing so: 15 s without one loses the place. Nobody waits more than
  10 min, and at most 100 lobbies wait (`--max-queue`). Beyond that, or for a
  race larger than the whole relay, Reserve is refused ("the relay is busy: try
  again in a few minutes"). Each keepalive's answer carries the position and an
  estimated wait (the same estimate, in order).
- **Lobby.** The header shows **Relay queue**. The host can use
  **Cancel start** to release the reservation. The lobby shows the queue
  position and estimated wait. The roster gives guests the same
  line. The wait is shown in minutes only when it is at least a minute and
  known. The race starts by itself when the grant arrives. A player who stops
  being ready cancels the wait. If the server never answers the Reserve (10 s),
  the race starts anyway (its channels then run at the lobby rate).
- **Bounded:** reservations (one per session, freed as above), queue entries
  (capped, expire). The per-session caps on channels still apply. Reserve needs
  the cookie, like every request that creates state.

### Abuse protection

The server is public, so it must not be usable to aim traffic at anyone, and
no table may grow without bound.

- **Return routability.** Every request that creates state or makes the server
  send to someone else, or ends something, needs a valid
  cookie. A spoofed source gets one Challenge per request, never larger than
  the request. Both ends of a relay channel have therefore proved their
  address, so a channel cannot be pointed at a victim.
- **The host's word.** Every player in a lobby knows its session token (their
  relay channels are made with it). Keepalive, Reserve, Release, Unregister and
  a repeated Register therefore count only from the host's own address. A host
  whose address changed (its NAT mapping moved) is heard again once the old
  address has been silent for 15 s (`host_move_ms`), within its new address's
  session cap.
- **Reported addresses.** The local addresses a game reports are passed on only
  when they are numeric and private, or the address it sends from. The game
  itself never looks up a name another player sent.
- **Replies to unverified sources.** These are only Challenge, Error(Version)
  and VersionInfo, each no larger than the request (a VersionQuery shorter
  than 160 bytes gets nothing). Every other Error comes after the cookie check
  and carries fixed text: it never echoes the request. Error(UpdateRequired)
  adds the configured latest version and release page, so it can be larger
  than the request, but only goes to a source whose cookie proved it receives
  there. Unknown datagrams get no reply.
- **Rate limits.** Defaults are in `RelayServer::Limits`. Most can be changed
  with `gt3r-relay` flags:

  | Limit | Default | Flag |
  |---|---|---|
  | Control datagrams per source IP (IPv6: per /64; keyed-hash buckets, fixed memory) | 10/s, burst 40 | `--ip-rate`, `--ip-burst` |
  | Control datagrams, all sources (a CPU guard) | 20000/s | |
  | Both again, separately, for datagrams without a valid cookie (forged sources cannot use up the real ones' share) | the same | |
  | Lookups of unknown codes per source IP | 10/min | `--misses-per-min` |
  | Lookups of unknown codes, all sources | 200/s | `--misses-per-s` |
  | Joins (Incoming to the host) per session | burst 10, then 1 per 2 s | |
  | Pending joins (nonces): per session and source IP (more replace its own oldest) / per session / total | 8 / 32 / 8192 | `--max-pending` |
  | Sessions: total / per source IP | 4000 / 8 | `--max-sessions`, `--sessions-per-ip` |
  | Relay channels: total / per session | 20000 / 120 pairs + its joins | `--max-channels` |
  | Racing links (link slots) / lobbies waiting for them | 1200 / 100 | `--relay-links`, `--max-queue` |
  | Racing links held or waited for by one source IP's lobbies | 120 | |
  | Links a race over a minute old keeps | those with traffic in the last 10 s (the others return with their traffic) | |
  | Racing channel, per direction (a flood guard) | 3 Mbit/s | `--channel-mbit` |
  | Lobby channel, per direction / all lobby channels | 256 kbit/s / 20 Mbit/s | `--idle-channel-kbit`, `--idle-mbit` |

  `--bench` (load testing only) lets loopback sources (127.0.0.0/8, ::1) past
  the per-IP limits. Nothing else changes, and it is never on by default.

  When a lookup limit is hit, every lookup from that source is refused,
  including one with the right code. The refusal happens before the lookup, so
  it reveals nothing about which codes exist.
- **Code guessing.** There are 31^8 ≈ 8.5·10^11 codes. Even at the global miss
  limit, with the server full (4000 sessions), a guess hits about once in 12
  days. That rate also needs over 1000 source addresses. With 6 characters it
  was once every 20 minutes. A hit only reveals the host's address and lets
  the guesser into the lobby, where the host can remove them.
- **Bounded state.** Sessions, joins and channels have caps and time out
  (60 s without keepalive, 120 s, 60 s idle). So do reservations and the
  queue (above). Per-IP session counts follow the
  sessions. The rate buckets are a fixed array. Codes and nonces come from
  SipHash in counter mode, so earlier ones do not predict later ones.
- **Logs.** stdout (journald) gets one line when a session is registered,
  closed or expires (code, and a tag for the host's IP on registration), one line per
  join (code and a tag for the joining player's IP), one when a race's slots
  are queued, granted or freed, and a stats line every minute. Version checks
  and refusals for an old version are only counted in that stats line (per
  platform), never logged one by one. A tag is a keyed hash of the IP (IPv6: its
  /64): the same all UTC day, with a new random key each day or restart, so tags
  cannot be reversed or matched across days. A server run with `--log-ips` logs
  the IPs (no port) instead; the startup lines say which. With `--geoip` each tag
  is followed by the player's country (`a1b2c3d4 (BR)`, `??` when unknown), from
  DB-IP's [IP to Country Lite](https://db-ip.com) (CC BY 4.0), which
  `tools/gt3r-relay/update-geoip.sh` fetches monthly. A reload (SIGHUP) reads the
  list again only when the file has changed, on a thread of its own: races go on
  meanwhile, and the old list answers until the new one is ready (or stays, when
  the new one cannot be read). Nothing else is recorded, and
  nothing goes to disk. The systemd unit gives the relay its own journal
  (`journalctl --namespace=gt3r-relay`), capped at 1 GB
  (`journald@gt3r-relay.conf`), so it never pushes the system's logs out.

### Versions and updates

The game's version has one source: `project(GT3Revisited VERSION x.y.z)` in
`CMakeLists.txt`. CMake writes it to `gt3r_version.h` (the window and app
metadata, the main menu, Settings, the online checks, the macOS bundle).
Android's `build.gradle` reads the same line: versionName `x.y.z`, versionCode
x·10000 + y·100 + z. A local build may add `-DGT3R_VERSION_SUFFIX=-dev`;
a nightly's x.y.z comes from `GT3R_VERSION_NUMBER` ([RELEASE](RELEASE.md#nightly-builds)).

**Comparison rules** (`net::GameVersion`, tested in `net_version_compare`):
- Online play needs x.y.z ≥ the relay's **min_online**. The suffix does not
  count: a 0.2.0-dev build plays where 0.2.0 does. A min_online of 0.0.0 (not
  set) allows every version.
- Through a relay, players race together when their **x.y** match
  (`net::same_online_line`): every 0.9.z races every other 0.9.z, never a 0.8.z
  or a 0.10.z. Patch releases keep online play compatible, so a new x.y is
  released only for changes that break it (physics, race rules, the protocol).
- The **update notice** shows when the relay's **latest** is newer: latest >
  x.y.z for a release, latest ≥ x.y.z for a suffixed build (0.2.0-dev is older
  than the 0.2.0 release).
- **Nightly builds** ([RELEASE.md](RELEASE.md#nightly-builds)) are suffixed
  builds of the next patch version (0.9.3-nightly.20261201 after 0.9.2): the
  relay's latest stays the newest release, so releases never hear of them, and
  a nightly shows the notice once the release of its x.y.z or a later one is out.

**The update check** (`net::VersionCheck`, `src/app/updates.*`):
- When: at startup unless `[online] update_check = off` (Settings → General),
  and on Settings → General → Check now.
- How: one VersionQuery to `gt3r.gameversions.com` on a background thread (the name
  lookup can block). Up to 3 tries a second apart, then it gives up. It never
  holds up the menus. What is sent: the game's version and platform (windows,
  macos, linux, android), nothing else.
- Cache: only answers marked with the official `update_source` are read from config.ini (`update_latest`,
  `update_min_online`, `update_url`, `update_checked`), so a start without a
  network still knows. `--shot` and other scripted runs ([TESTING.md](TESTING.md#scripted-runs))
  use only the cache unless `GT3R_UPDATE_CHECK=1`, so they never reach a live server.
- Under a launcher that installs releases itself (`RECOMPLAUNCHER=1`,
  `platform/launcher.h`): the check runs the same (startup setting, Check now,
  scripted runs, cache), but only "required" is shown: `net::update_prompt` /
  `net::show_startup_prompt` with `launcher` never return Available (tested in
  `net_update_prompt_rules`), so a newer release online play doesn't need gets
  no dialog and no badge. The "required" dialog says the launcher installs
  updates and has one **OK** button: no Download update, Later or Release notes
  (OK still remembers the release, so the startup dialog shows once per release).
  Settings → General names the toggle "Online version check", says "Up to date
  for online play" instead of "Version x is available", and hides Download
  update and Release notes.

**The update dialog** (`src/app/updates.*`; drawn by App over any screen,
modal; pad, keyboard, mouse and touch):
- **Update available** (latest is newer): "GT3 Revisited <latest> is
  available. You have <ours>."
- **Update required to play online** (below min_online): "Online play needs
  GT3 Revisited <min_online> or newer. You have <ours>. Offline play is not
  affected."
- Buttons: **Download update** (default focus) opens this platform's package
  (below), **Later** closes, and a **Release notes** link opens the release
  page. Circle / Triangle / Esc mean Later.
- **At startup** it shows once per release, over the main menu, the first-run
  screen or the game's title page (`Screen::update_prompts`). Later stores the
  release in `[online] update_dismissed`; it shows again only for a newer one
  (`net::show_startup_prompt`, tested in `net_update_prompt_rules`).
- **Online battle** opens the "required" dialog every time it is entered while
  this game is below min_online, when Create a session / Join with a code is
  chosen anyway, and when the relay answers UpdateRequired. After Later the
  lobby stays open for Host / Join by address.
- **Afterwards:** a small badge beside the version in the main menu's title bar
  ("Update available" / "Update required for online") opens the dialog (tap,
  click, or Up from the top row and Cross). Settings → General has **Download
  update** (the dialog) and **Release notes**.

**Downloads.** Every GitHub Release carries its packages under
stable names, so `https://github.com/<owner>/<repo>/releases/latest/download/<name>`
is always the newest:

| Platform | Stable asset |
|---|---|
| Windows x64 | `gt3r-windows-x64.zip` |
| macOS arm64 | `gt3r-macos-arm64.zip` |
| Linux x86_64 | `gt3r-linux-x86_64.tar.gz` |
| Android (arm64, x86_64) | `gt3r-android.apk` (only when the APK was built) |
| Meta Quest (the VR build, `GT3R_XR`) | `gt3r-quest.apk` (likewise) |
| Windows x64, the VR build | `gt3r-windows-x64-vr.zip` |
| Linux arm64, the VR build (also flat) | `gt3r-linux-arm64-vr.AppImage` |

The relay's `release_url` may hold an `{asset}` placeholder
(`net::update_links`, `net::release_asset`; tested in
`net_release_asset_per_platform` and `net_update_links`):
- **Download update** opens the URL with `{asset}` replaced by this
  platform's name.
- **Release notes** opens the URL cut at `/download/`, i.e.
  `.../releases/latest` on GitHub.
- A platform without a package (Windows arm64, Intel macOS, Linux arm64, iOS)
  gets the release page for both. So does a URL without the placeholder.
- **Caveat:** if a release lacks a platform's stable asset, that platform's
  direct link answers 404. Without the Android signing key there is no APK, so
  set the key up before the first release that players update to.

**Enforcement on the relay** (`net_relay_min_online_enforced`):
- Requests that create state from a game below min_online get
  Error(UpdateRequired): Register, Lookup, Reserve, and a Bind that would add a
  channel or a channel end.
- This happens after the cookie check, like every other error. The reply
  carries fixed text, the latest version and the release page.
- Not refused (they create nothing new): Keepalive, Unregister, Release, and a
  Bind that refreshes an end the sender already holds.
- So a lobby made before min_online was raised keeps running and finishes its
  race. Its next race start (Reserve) is refused: the host's lobby shows
  "Relay server: update required to play online: version x.y.z" and stays open.
- A game refused while hosting or joining ends that attempt with the same
  text. The lobby then switches to its "update required" state, with the
  release page from the error.

**Players join hosts of their own x.y** (`net_relay_same_line_join`,
`net_relay_same_line_client`):
- Register keeps the host's version (its tag's, for another game). A Lookup
  from another x.y is refused after the code is found, before the join limits
  (it creates no pending join):
  - older than a host on the latest release's x.y: Error(UpdateRequired), the
    same answer as below min_online, so the update dialog opens;
  - older than a host on an older x.y: Error(Denied) "the host has version
    0.9.1 (you have 0.8.0): update to join" (the latest release would not
    match that host either);
  - newer than the host: Error(Denied) "the host has version 0.9.1 (you have
    0.10.0): the host needs to update".
- Every released game shows the relay's text when a join fails ("Disconnected:
  ..."), so the rule needs no game update.
- The first GT3 releases with protocols 6, 7 and 8 are 0.8.0, 0.10.0 and 0.11.0 respectively.
  With min_online unchanged after a new x.y, players who have not updated keep
  racing each other; they are only kept out of lobbies of the other x.y.
- An unknown version (0.0.0) matches any, like min_online 0.0.0.

**Direct-IP sessions** (Host / Join by address, no relay) need the same x.y.z
on both sides (the suffix does not count), on top of the game protocol check.
- The host refuses a different version in Hello. The joiner's message says
  who must update: "update required: the host has version 0.2.0 (you have
  0.1.0)", or "the host has an older version (…): the host needs to update".
- Welcome carries the host's version (older games ignore the extra string). A
  joiner leaves a host whose version differs, or a host too old to send one.
- Through a relay, the relay decides instead: min_online and the same x.y
  (`net_direct_ip_needs_same_version`).

**Relay configuration:**
- Flags `--latest`, `--min-online`, `--release-url`, or a versions file
  (`--versions-file`; the systemd unit uses `/etc/gt3r-relay/versions.conf`).
  The file holds `latest = x.y.z`, `min_online = x.y.z` and
  `release_url = https://...` lines (at most 128 characters; `{asset}`
  allowed, see "Downloads"), which win over the flags.
- `systemctl reload gt3r-relay` (SIGHUP) re-reads the file. Sessions,
  channels and reservations stay. A file that does not parse (bad version,
  URL, unknown key, min_online above latest) is refused and the previous
  values stay; the log says so.
- Unconfigured (no flags, no file), every version may play and the check
  reports no release.

**Announcing a release from your relay:**
1. Publish the release with its stable-name packages (the workflow's
   `release` job attaches them).
2. If the rendezvous protocol or the relay changed, deploy the relay first:
   `tools/gt3r-relay/deploy.sh root@<server>`. An update keeps
   `/etc/gt3r-relay/versions.conf`.
3. `tools/gt3r-relay/set-versions.sh root@<server> <x.y.z> [min_online] [url]`.
   min_online and the URL are kept when left out (the first run sets
   min_online to the new version and needs the URL, e.g.
   `https://github.com/<owner>/<repo>/releases/latest/download/{asset}`).
   Raise min_online only when the online protocol or the rendezvous changes:
   the same-x.y rule already keeps different lines apart. The script writes
   the file, reloads the relay, and prints its "reload:" log line with the new
   values. Games older than min_online can no longer create or join sessions;
   they show the update dialog.

### Other games on one relay

A relay can serve other apps built on the engine, each with versions of its
own (`net::GameTag`; tested in `net_game_tag_wire`,
`net_relay_versions_per_game`, `net_relay_versions_file_games`,
`net_version_check_game_tag`, `net_session_game_tag`).

**The game tag.** Any request may end with `str id, ver` after its own
fields and before the padding: the game's id (1 to 32 of `a-z 0-9 . _ -`)
and that game's version.
- A request without one is the relay's **main game**'s: the padding's zero
  byte reads as an empty id. Requests from this game carry none.
- A tagged request is held to **that game's** min_online, by the tag's
  version, and joins hosts of the same x.y of that game. A game the relay does not list has no versions: every version of
  it may play.
- Its header still carries the engine's version (`net::this_game_version()`).
  A relay from before game tags ignores the tag and judges that version
  against the main game's min_online, so another app reaches older relays
  while its engine is current.
- An app sets it with `Session::set_game_tag` (and its own version for
  direct-IP checks with `Session::set_game_version`).

**Sessions are kept apart.** A session belongs to the game its host's
Register named. A Lookup from another game, or from the main game for
another game's code, gets the unknown code's answer ("no session with that
code"), and counts against the lookup limits like one. So a code typed into
the wrong game finds nothing, before the players' own disc check
(Hello) would refuse the join (`net_relay_sessions_per_game`).

**Counts.** The stats line's version checks (by platform), "refused as
outdated" and "joins refused as another version" stay the main game's, as before other games shared the relay;
its sessions, channels and links are every game's. Each game the versions
file lists follows at the end of the line, and the unlisted ids together as
`(unlisted)` (made-up ids cost no memory):
`; [example] 2 sessions, 40 version checks, 0 refused as outdated, 0 joins
refused as another version`. The
line is unchanged while the file lists no games.

**VersionQuery with a tag** is padded to `kTaggedVersionQuerySize` (199
bytes). The VersionInfo then carries that game's versions and the id after
the page, so the reply is still smaller than the query.
- `VersionCheck::start(..., tag)` sends it.
- An answer without the id comes from a relay without games and counts as
  no answer ("announces no versions for this game"), so the app shows no
  notice instead of the main game's.

**The versions file.** A `[id]` line starts another game's keys. Keys before
the first one are the main game's.

```
latest = 0.9.0
min_online = 0.9.0
release_url = https://github.com/<owner>/<repo>/releases/latest/download/{asset}

[example]
latest = 0.1.0
min_online = 0.1.0
release_url = https://github.com/<owner>/<other-repo>/releases/latest/download/{asset}
```

- A game's keys left out are 0.0.0 / none, never the main game's.
- The flags set only the main game. The games are the file's alone, so a
  reload drops a game taken out of the file.
- Each id appears once. A bad id fails like any other bad line: the
  previous values stay.
- `set-versions.sh --game <id> ...` writes one game's section and keeps the
  rest of the file.
- The relay's log names the game of a tagged session: "session X registered
  by a1b2c3d4 (BR) for example".

### Running your own relay

The game's default server is `gt3r.gameversions.com` (`kDefaultServer` in
`src/app/screen_online.h`). Anyone can run a relay of their own: players
reach it by entering its name or address under "Relay server" in the lobby
(`[online] server`), and a build of your own can make it the default by
changing `kDefaultServer`. Give it a DNS name that points straight at the
server (UDP 47631), not through an HTTP proxy, since the relay is plain UDP.
Deploy a new relay before releasing a game build with a new rendezvous
version: older games then get "please update the game".

For players spread over a continent, run one server near its middle: in the
US, coast-to-coast players then see roughly 15–35 ms extra on
a relayed pair, and nothing on direct pairs. Any small Linux VPS works (1 vCPU
/ 512 MB). Relay traffic is only for pairs that cannot connect directly.

**Capacity and cost, rule of thumb** (measured; IP/UDP headers included):

- One link (a relayed pair, both directions): 60 datagrams/s each way,
  0.18 Mbit/s into the relay and 0.18 Mbit/s out.
- A fully relayed 2-player race is 1 link: 0.18 Mbit/s each way. A fully
  relayed 6-player race is 15 links: 2.8 Mbit/s each way.
- 300 slots in use: 55 Mbit/s each way, 36,000 datagrams/s relayed.
- Traffic: each slot in use around the clock is about 120 GB a month (in
  plus out; half of it each way): about $1.20 at a typical $0.01/GB beyond a
  plan's included transfer. Real use is far lower: slots are only held while racing.
- CPU: measure the server with the benchmark below. On an M-series Mac the
  relay used about 8.4 µs of CPU per relayed datagram, so 300 links took
  ~30 % of a core (indicative only: macOS syscalls differ from Linux, and a
  VPS core is slower).

Use a server with an IPv4 address (IPv6-only servers can't be reached by
IPv4-only players), e.g. Debian or Ubuntu. Then, from this repository:

```bash
tools/gt3r-relay/deploy.sh root@<server IP>   # builds and installs over SSH; run again to update
tools/gt3r-relay/deploy.sh root@<server IP> --when-idle   # an update that restarts only with no sessions open
```

The script copies only the relay's own sources (20 KB, no game code or
data), installs g++ / cmake, and builds on the server. It installs
`/usr/local/bin/gt3r-relay` and the hardened systemd unit, opens UDP 47631 in
ufw if ufw is active, and starts the service. Alternatives:

```bash
# Docker (from the repository root)
docker build -f tools/gt3r-relay/Dockerfile -t gt3r-relay .
docker run -d --name gt3r-relay --restart unless-stopped -p 47631:47631/udp gt3r-relay

# or plain: build without SDL or the game, install with systemd
cmake -S tools/gt3r-relay -B build-relay -DCMAKE_BUILD_TYPE=Release && cmake --build build-relay
sudo cp build-relay/gt3r-relay /usr/local/bin/
sudo cp tools/gt3r-relay/gt3r-relay.service /etc/systemd/system/
sudo systemctl enable --now gt3r-relay
```

- Open UDP 47631 in the VPS firewall.
- Point a DNS name at the server (e.g. `relay.example.org`).
- Either set `kDefaultServer` in `src/app/screen_online.h` before building
  the game, or have players enter it under "Relay server" (`[online] server`).
  Update checks always use the official server. A custom relay can refuse a version but cannot supply an update link.
- The server logs one line per session event, plus a stats line every minute
  (sessions, channels, pending joins, links in use / capacity, racing and
  queued lobbies, relayed / dropped, the busiest channel, challenges, rate
  limited, the typical race length, version checks per platform, requests
  refused as outdated, joins refused as another x.y). At startup and on each reload it logs the versions in
  force. Limits are flags (`gt3r-relay --help`); the systemd unit passes the
  main ones. Read the log with `journalctl --namespace=gt3r-relay`.
- It asks for 4 MB socket buffers (`--buffers-kb`). Linux caps that at
  `net.core.rmem_max` / `wmem_max` (often 208 KB); the startup line shows what
  it got. Raise them for bursts:
  `sysctl -w net.core.rmem_max=4194304 net.core.wmem_max=4194304`.

### Benchmark

`gt3r-relay-bench` (`tools/gt3r-relay/bench.cpp`, built by the standalone relay
CMake and installed by `deploy.sh`; no SDL) runs simulated relayed races
against a relay. It uses the real protocol (cookies, register, lookups, binds,
reservations, keepalives). A lobby is six sockets with 15 links, and every
player sends a 126-byte datagram on each of its channels at 60 Hz, like a
fully relayed six-player race. Each step reports:
- links racing and lobbies queued;
- datagrams/s and Mbit/s into and out of the relay;
- loss;
- relay-added latency p50 / p99 (send → relay → receive, timestamps in the
  payload);
- with `--pid`, the relay's CPU time during the step (Linux `/proc/<pid>/stat`,
  macOS `proc_pid_rusage`): CPU seconds per million relayed datagrams, and the
  datagram rate and link count 70 % of one such core would carry;
- the generator's own CPU.

When both run on one machine they share its CPU (the output says so). On
Linux the generator batches with `sendmmsg` / `recvmmsg`. The relay must run
with `--bench`, and with enough slots for the ramp. Never use `--bench` on the
public port.

```bash
# on the server (a second relay on another port; the live one keeps running,
# but shares the CPU: run it at a quiet time, or stop the service first)
gt3r-relay --port 47700 --bench --relay-links 10000 --quiet &
gt3r-relay-bench --server 127.0.0.1:47700 --ramp 50,100,200,300,400,600 --duration 10 --pid $!
kill %1
```

Local run (M-series Mac, macOS, relay and generator on the same machine;
indicative only):

| links | datagrams/s in = out | Mbit/s each way | loss | p50 / p99 ms | relay CPU | CPU s per M datagrams | links at 70 % of a core |
|---|---|---|---|---|---|---|---|
| 50 | 6,000 | 7.4 | 0 | 0.11 / 0.67 | 6 % | 10.7 | 545 |
| 100 | 12,000 | 14.8 | 0 | 0.14 / 5.4 | 12 % | 9.9 | 589 |
| 200 | 23,800 | 29.3 | 0 | 2.9 / 33 | 23 % | 9.6 | 607 |
| 300 | 36,000 | 44.4 | 0 | 1.8 / 3.7 | 30 % | 8.4 | 695 |
| 400 | 48,000 | 59.1 | 0 | 1.6 / 3.9 | 40 % | 8.4 | 698 |
| 600 | 72,000 | 88.7 | 0 | 1.2 / 5.1 | 58 % | 8.1 | 725 |

An earlier run went further: 1000 links used 94 % of the relay's core (no
loss, p50 25 ms), and 1500 links saturated it (33 % loss). The latency spikes
at 100–200 links are the busy desktop, not the relay.

## Testing

- Unit tests: `net_*` (the wire format bit for bit, loopback sessions with and
  without 30 % packet loss, rejection, an older protocol told to update:
  `net_old_protocol_told_to_update`).
- Disc tests (`GT3R_DISC`; tests/test_net_exact.cpp): two players' machines in one
  process, each its own `ExactField` with the other car posed from the other's
  states through the wire format:
  - `net_exact_posed_car_contact`: a posed car driven into our parked car pushes it,
    the hit for its owner points against its motion, the posed record keeps the
    pose, a ghost drives through;
  - `net_exact_contact_impulse`: the other machine's impulses on our record;
  - `net_exact_duel`, `net_exact_duel_contact`, `net_exact_duel_ai`,
    `net_exact_duel_autopilot`: a lap of Trial Mountain 0-150 ms apart (line drivers,
    a ram at the start, the race's AI from the start, the autopilot's configuration 3
    with states out of order): both finish, each sees the other's finish where its
    owner had it, no cheat warning;
  - `net_exact_stalled_machine`, `net_exact_prediction_beats_dead_reckoning`,
    `net_exact_shadow_cost` (the figures above).
  - tests/test_net_cpu_cars.cpp: `net_cpu_cars_race` (CPU cars through the race screen's paths, "CPU cars" above),
    `net_cpu_cars_shadow_skill` (a CPU car's prediction drives with its skill); `net_cpu_cars_session` (no disc:
    the lineup, ids, states, finishes and contacts through loopback sessions).
  The `net_relay_*` tests cover the server: code joins, relay fallback, cookie
  challenges and rollover, spoofed binds, rate limits, join caps, and old
  protocol versions. They also cover link slots:
  - grant and release (Release, unregister, 10 s without traffic);
  - queue order and the 60 s skip rule (known and unknown estimates);
  - the queue cap, expiry, and keepalives to hold a place;
  - `--bench` (loopback only);
  - a direct-only lobby never queues;
  - a lobby that waits for a full relay, starts by itself, cancels;
  - per-link traffic of a fully relayed six-player race
    (`net_relay_traffic_per_link`, the figures above).
- Lost messages while joining by code (tests/test_net_join.cpp, `net_join_*`): each kind of message between player, host
  and server lost once, a host whose answers are lost, a host that is never told, refusals and cancelling.
- Versions: `net_version_compare` (the rules), `net_relay_version_query`
  (round trip, reply no larger than the query, no cookie, counted not logged,
  rate limited), `net_relay_min_online_enforced` (each state-creating request
  below / at / above min_online), `net_relay_versions_reload` (the file,
  reload keeps sessions), `net_relay_unconfigured_allows_all`,
  `net_relay_update_required_client` and
  `net_relay_update_required_at_race_start` (the game's handling),
  `net_version_check_roundtrip` (the background check, and its time-out),
  `net_direct_ip_needs_same_version`.
- The loopback tests do not depend on how fast the machine runs them (they
  used to fail now and then while other builds loaded the CPU):
  - Simulated clock: `net::set_clock` swaps `now_ms()` for the sessions, their
    receive threads and the relay server. The tests' `FakeClock` moves 5 ms per
    pump step (with a real 5 ms sleep), so timers such as resends, punch
    give-up, relay fallback, time-outs, rate limits and cookie windows count
    pump steps rather than wall time.
  - Link slot tests: the server runs on `receive` / `tick` with the test's
    `now`. Its replies go to in-memory mailboxes (`RelayServer::set_send_hook`),
    because loopback UDP is delivered asynchronously on macOS.
  - Waiting for datagrams uses bounded loops that stop as soon as the
    condition holds, not fixed sleeps.
- Two instances on one machine, directly or through a relay on localhost (for test
  runs, use two portable copies of the app, `portable.ini` in each one's data folder,
  with `[audio] music_volume = 0.00` and `sfx_volume = 0.00` in its config.ini;
  `GT3R_NET_DEBUG=1` logs our car, the posed car and the newest state twice a
  second; each contact is logged, and a summary at the finish):

```bash
GT3R_RACE="auto=1,cam=1" GT3R_ONLINE="host,players=2,course=trialmt,laps=2,car=r34_gtr_v_99" \
  gt3r disc.iso --screen online
GT3R_RACE="auto=1,cam=1" GT3R_ONLINE="join=127.0.0.1,car=supra_rz_97,name=Two" gt3r disc.iso --screen online
# through a relay: build/gt3r-relay --port 47751, then
#   host: GT3R_ONLINE="host,...,server=127.0.0.1:47751,codefile=/tmp/code.txt"
#   join: GT3R_ONLINE="server=127.0.0.1:47751,codefile=/tmp/code.txt,car=supra_rz_97,name=Two"
```

  To check arcade car downloads, install `examples/mods/example_coupe` only
  on the host. In the commands above use `mods=1,car=gt3r_concept_coupe_24`
  on the host and add `accept=1` on the guest. The guest logs the install
  before the race starts. The host logs `arcade car gt3r_concept_coupe_24,
  tyre stage 10`. Swap the cars and the installed mod to check the other
  direction, with `accept=1` on the host.

  Measured on an M-series Mac with `auto=1` (the race's AI drives both cars),
  through the relay, two laps of Trial Mountain: both finished (207.809 s and 210.766 s)
  and each machine saw the other's finish at its owner's time; about 12,700 states each;
  the cars touched side by side at 165 km/h for 0.7 s (13 and 18 responses), seen by
  both machines at the same steps with the same cars' positions to 2 cm and impulses
  within 4 % (3.18 / 3.22 kN·s the first), so no Contact message had to be applied; no
  warnings. A one-lap race with no contact finished 107.30 s / 107.46 s, as
  `net_exact_duel_autopilot` (107.30 s / 107.49 s).

## Plan

1. ~~Netcode core: compact state with inputs, client mesh with hole punching
   and relay fallback, receive thread, continuous clock sync, ghost
   threshold.~~ (done)
2. ~~Rendezvous / relay server (`tools/gt3r-relay`): session codes, endpoint
   exchange (no port forwarding), per-pair relay fallback.~~ (done; deploy it:
   "Running your own relay")
3. ~~Cars: garage cars as descriptors; mod cars as validated, content-addressed
   packages offered for download.~~ (done; fuzz targets: "Fuzzing" above)
   - **Package validation:**
     - allowed file types only (`.ini`, `.glb`, `.png`);
     - a package may not replace game files;
     - relative, plain paths only;
     - size and count caps;
     - strict parsing with limits (image size, glTF counts and bounds);
     - `.ini` keys and physics values checked against plausible ranges;
     - fuzz targets for the PNG / glTF / JSON / ini readers under
       AddressSanitizer.
4. ~~Feel and fairness: physics-based prediction, contact messages, ghosting at
   the start and for lapped cars, lobby car rules, cheat warnings and removing
   players.~~ (done)
5. ~~Races on the exact core: posed remote cars, exact prediction shadows,
   protocol 4.~~ (done)
6. ~~CPU cars on the empty places (protocol 5).~~ (done; "CPU cars" above)
7. Later: input-only lockstep or rollback ("Later: input-only lockstep" above).

## Known issues

- Remote players' engine notes use their car's opponent engine sound; turbo /
  whine extras are not sent.
- No online replays yet (they would need the remote snapshots recorded too).
- No 2P split screen combined with online players.
- Two game versions whose parameter block builder differs see each other's cars as
  "different on this disc" (the digest compares builds, not only discs).
- A remote car is drawn and heard from its prediction shadow's record (its own tyre
  smoke, wheels and engine as the shadow runs them), not its owner's.
- Players' IP addresses are visible to the other players (inherent to peer
  links; `GT3R_NET_FORCE_RELAY=1` sends everything through the server instead).
- The relay is built and run on Linux (Debian, g++) and macOS (clang); the
  Windows build compiles but is not run as a server.
