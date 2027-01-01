# GT3 Revisited 0.12.1

Choose a standing or rolling start, build a grid by country and drivetrain, and hear pit calls from race display mods. Full lighting now keeps cars hidden in thick dust and shaded roads out of direct sunlight.

**Before updating**, finish suspended races in the build that saved them. GT Mode saves carry over. Join by code with other 0.12.x players. For LAN or direct connections, use the same full version.

## Build a race

- In GT3 and Gran Turismo Concept, change **Start type** in Quick Race, Arcade and custom races. Choose **Standing** for a grid countdown, **Rolling** for a five-second run-up or **Default** to keep the original start (#962).
- In the [Event creator](MODDING.md#the-event-creator), press Square for **Filter / Sort**. For example, combine **Country → Japan** and **Drive → 4WD**. Compare stock figures across makers and keep the filters for your next opponent (#951).
- In fields larger than six, cars can pass through one another once all four wheels are on pit pavement. Clipping the edge of the lane still counts as contact. Cars leaving the pits become solid again once they clear other cars (#964).
- When an online lobby offers a missing course, car, wheel or livery from GameBanana, choose the full ZIP or a transfer from the other player. The game checks that the content matches before using it (#963).

## Displays and sound

- Approved [race displays](OVERLAYS.md#api-2-for-race-broadcasts) can use the player's gear ratios and torque curve, track layout, pit lane, targets and section times. A display can play a pit call in your menu language and discard a queued call once it’s out of date. Switch off **Play sounds** to keep the display silent. Thanks to @MrGarapablo (#944, #952, #965, #968).
- Mod authors can [adjust individual sound effects](MODDING.md#sound-effect-volume) or give players volume sliders. The [publishing guide](MODDING.md#publish-your-mod) covers GameBanana packaging and updates (#973, #976).
- @MrGarapablo also helped make mod courses with pictures match across platforms, even when players installed the ZIP themselves (#945).

## Driving, menus and graphics

- Remap digital steering separately from the stick. When a key conflicts with another action, you can remove just that steering binding (#974).
- Track and class previews no longer flash the previous movie. Attract demos fade through black. On 16:10 displays the pause and replay menus lose a dark seam at the edge (#948, #950).
- Dust on Smokey Mountain obscures cars and lamps under Full lighting. Road highlights respect shade, flat roads lose a dotted shadow band and car shadows stay visible over raised kerbs (#947, #949, #969, #975).
- Thanks to @Alexun78 for skipping work on wet-road reflections outside the view or too small to show, and for making music tests more reliable on busy machines (#961, #954).
- Thanks to @ArakiW for reducing work on reverb, animated palettes, smoke, lights and model updates, and for improving gamma correction on OpenGL ES (#956–#960).

[All changes since 0.12.0](https://github.com/matt-pulsipher/GT3-revisited/compare/v0.12.0...v0.12.1)

# GT3 Revisited 0.12.0

Use GT3’s built-in [GameBanana](https://gamebanana.com/games/26834) browser to find, install and update mods. Earn RetroAchievements in Casual Mode and check which challenges you have left. Custom events can now require pit stops and driver changes.

**Before updating**, finish suspended races in the build that saved them. Your GT Mode saves carry over. Everyone in an online lobby needs 0.12.

## Built-in GameBanana mod browser

- In [Mods](MODDING.md#gamebanana-mods), select **Browse Mods** or press **R2** (**C** on a keyboard). On small screens, open **Mod tools**. Filter by category, search by title or author, sort by popularity or date and preview screenshots. **Download & review** shows where the files will go before you confirm (#936).
- Choose **Check for updates** to review a newer version. Compatible single-mod updates keep your folder, per-disc preferences, priority and settings. The browser flags local edits and changes to the package layout before replacing files.
- In **Mods**, select an installed mod and choose [Settings](MODDING.md#installed-mod-settings), or press **L2** (**Z** on a keyboard). The editor also works offline for ZIPs, copied folders and RecompLauncher installs. Adjust priority and shader parameters, reset one value or all defaults, then save or discard your edits.
- Authors can add [switches, choices and sliders](MODDING.md#author-defined-settings) to a mod. Gold values mark settings you changed. Enabling a pack and approving its scripts are separate choices.

## RetroAchievements in Casual Mode

- Open **Setup & tools → RetroAchievements** on the home menu or **Settings → General → RetroAchievements → Casual Mode**. Sign in, wait for the unlocked count, then start a challenge. Filter by **All**, **Locked** or **Unlocked** to check progress (#937).
- Casual Mode supports US, European and Japanese GT3 discs. Gran Turismo Concept remains playable without achievements. Unlocks come from live play. Loading a save, watching a demonstration or replaying a race cannot award previous wins. Hardcore and leaderboard submissions are disabled.

## Racing and custom events

- In offline fields of more than six cars, computer drivers slow for traffic ahead, give cars alongside more room and avoid cutting too far inside corners. Six-car fields and online races keep their existing driving rules. Thanks to @Alexun78 (#834).
- Mod cars with custom gear ratios can now back up correctly even when the donor uses a gearbox calculated by the game. This also fixes reverse on affected electric conversions. Thanks to @Alexun78 (#892).
- [Offline event rules](EVENT_RULES.md) let authors require tire service, set a relief driver for a particular stop and add time penalties for missed stops, contact or leaving the track. Penalties adjust the classification while lap times stay as driven. The *Two Stints* example appears in **GT Mode → Race map → Custom Events** once installed (#900).
- Set tire wear to **1x**, **2x** or **4x** in a custom event file. Adjust computer drivers' corner speeds, braking, road position and behavior in traffic for the whole field, a single entry or a stretch of track. The changes stay with that event and its recordings (#928).

## Race displays, cameras and replays

- [Lua mods](OVERLAYS.md#try-an-example) can add shift lights, lap deltas, proximity radar or a timing tower. **Engine Curve Peaks** labels maximum power and torque on the Car database's **Power** tab. Approve each feature in the mod's settings, then choose **Save changes**. Scripts start off and changes to their code or permissions require fresh approval.
- Offline, let **Race Director** follow battles in replays, use **Sense of Speed** to widen a driving view with speed or keep the car in frame with **Car Framing**. **Race Report** can export the last offline result (#900, #929).
- Stepping back through a paused replay reuses nearby race states. The game keeps more seek points when memory allows. Replay lists read only the details they show. Exporting a sequence of PNG frames is faster (#881, #893, #875, #932).

## Online battle

- Under [Race rules → Race display mods](OVERLAYS.md#online-races), the host chooses **Off** (the default), **Player only** for instruments and lap timing, or **Full** to include opponents, gaps and race events. Set the rule before guests ready up. Each player installs and approves their own scripts. Camera control, results export and custom event rules remain offline.
- The game keeps drawing while it looks up the server. Code joins can recover from a missed relay announcement. Lobby downloads adapt to the connection, and steady connections can start the countdown sooner (#889, #879, #871, #898).
- The reverse-gear fix changes the physics data for some mod cars. Version 0.11 can reject the same car built by 0.12. The two versions race separately even though both use protocol 8. On LAN or by address, use the same full version.

## Menus and controls

The media viewers and sound tools are grouped under **Developer tools**. Remapped keys now trigger only their assigned actions. If you bind W to Up, pressing it in Settings only moves the selection up (#869).

## Graphics and performance

- Cars and wheels now block the glow of lights behind them. Hood and roof views no longer pick up dark wheel silhouettes from ray-traced lighting. Thanks to @Alexun78 and @MrGarapablo (#884, #939).
- Metal prepares more shaders in parallel on first launch. Ray-tracing shaders compile in the background. The game reuses the paused picture and draws less often while minimized (#876, #890, #872, #896).
- HD texture packs load faster. The game imports custom courses once, reads less from mod car models at startup and avoids rescanning unchanged music. Saving textures, photos and screenshots interrupts play less often.
- Moving a save folder and opening a long list of saves are faster. Quick race, Event creator and Car database load menu pictures as you need them. Quitting no longer waits for background tasks to wake up.
- The renderer builds on 32-bit ARM again. Thanks to @fsanches (#852).

[All changes since 0.11.1](https://github.com/matt-pulsipher/GT3-revisited/compare/v0.11.1...v0.12.0)

# GT3 Revisited 0.11.1

This patch fixes an Android issue that could hold the game at 30 fps with a higher target selected. You can now choose **90 fps** or **120 fps** in **Settings → Display → Frame rate target** when your display offers the matching refresh rate at its current resolution.

The GT3R menu shortcut now shows the button you mapped to Select.

## Android frame rates

- With **Automatic** thermal control, **Unlimited** uses the fastest refresh rate the display supports. For example, a 144 Hz screen gets a 144 fps ceiling even if Android starts the game at 60 Hz.
- When the device heats up, Automatic can lower high targets to 60 fps and raise them again as it cools. Choosing 30 or 60 fps keeps that target.
- For uncapped rendering, choose **Unlimited**, turn **Thermal control** off and disable **VSync**. Android can still limit performance.

# GT3 Revisited 0.11.0

The Revisited menus now use the full landscape screen. You can search for cars, browse courses with previews and scroll through the online grid while keeping your race settings in view.

**Playing online?** Everyone in the lobby needs 0.11. Update together before hosting. Finish any suspended race in the build that saved it before updating.

## Setting up a race

- In Quick race, choose tires for your car or set them for each opponent in a custom grid. You can also change the whole field at once. Thanks to @deepforestfish for the original tire option (#836).
- If the host uses a mod course, you can download the required files in the lobby. Everyone must have a matching course before the race starts. The game keeps conflicting local files intact.
- Mod cars can use different wheels and tire images on each axle. The lobby offers missing front and rear wheels together.

## Display and controls

- Choose **30 fps**, **60 fps** or **Unlimited** under **Settings → Display → Frame rate target**. At 30 fps the game still samples input at 60 Hz. VR follows the headset.
- Adjust rumble strength for each player. Android can reduce the frame rate as the device warms up and raise it again as it cools.
- Custom shaders can use scene depth. This release also fixes tire spray on Vulkan, a Mesa graphics crash and excessive glow on cars and rims.
- The log now records memory use and breaks down slow frames to help diagnose performance problems.

# GT3 Revisited 0.10.0

Online battle now lists lobbies on your local network. You can see drivers’ names over their cars and host a race limited to favorites and garage cars.

**Playing online?** Update everyone in the lobby. Version 0.10 sends more precise car motion data and cannot race with 0.9 clients. For direct connections, use the same game version on each device.

## Other changes

- The **Building shaders** screen shows when the game prepares the graphics pipelines for menus and races.
- [Shader mods](MODDING.md#shader-mods) can apply custom effects to the 3D picture.
- The lobby identifies the mod it offers to download and explains what happens if you skip it.
- The game waits for the host’s clock before starting a network race. LAN discovery also works after long sessions.
- The car selection screen displays more characters in manufacturer names.
- The log and `--version` identify the build and its original project. Include the log when reporting a problem.
- The Mazda 787B in GT3: Concept has more even wheel lighting and a fix for the black wedge on its roof (#784).
- Suspend a race from the pause menu and resume it later. Thanks to @aozerbe (#766), who also fixed showroom reflections and Android pipeline caching (#785).
- Android requests the display’s fastest refresh rate, and Windows handles full paths in mod car files. Thanks to @Alexun78 (#757, #775).

# GT3 Revisited 0.9.7

GT3 Revisited 0.9.7 adds replay scrubbing, optional modern lighting with ray tracing, a benchmark that picks the graphics settings for your device, and packages for the Steam Frame and other arm64 Linux devices. Races also draw faster, most of all on phones and tablets.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Replays: pause, step and jump through any replay (#737, thanks @aozerbe; #751):
  - Square pauses with a timeline; L2 / R2 step a frame, L1 / R1 jump 10 s back or 5 s on
  - Triangle changes the speed: 1x, 2x, 4x, 1/4x, 1/2x
  - Drag along the timeline with a mouse, a finger or the VR pointer
  - R3 while paused opens Photo mode on that frame
- Lighting & shading (Settings → Display, Original by default; needs Vulkan or Metal and fast graphics hardware) (#724, thanks @keylimesoda; #739, #763):
  - HDR & bloom: a wider range of brightness, with bright lights and the sky glowing softly
  - Full: also shaded paint and road, headlamps and street lamps that light what is around them, soft car shadows and motion blur
  - For the single-player view; split screen, VR, photos and video exports keep the original look
- Ray tracing (Settings → Display, off by default; needs Lighting & shading at Full) (#746, thanks @keylimesoda):
  - Shadows only: sun and headlight shadows
  - Standard: also reflections on car paint, glass and wet roads
  - Full: sharper shadows and reflections, and light bounced from the surroundings
- Tire spray & dust: Volumetric spray, dust and snow that swirl in the cars' wake (Settings → Display, Original by default) (#724, thanks @keylimesoda; #739)
- Performance benchmark (Settings → Display; not on iOS): runs a short race and sets the Automatic graphics settings for 60 fps on your device; settings you changed yourself are kept (#759)
- Car reflection method (Settings → Display): per pixel, as GT3 weighs it, or per triangle, which is lighter; Automatic picks per pixel on computers and per triangle on phones and tablets (#749)
- Scenery draw order (Settings → Display): grouped for speed, or the game's own order; Automatic groups on phones and tablets (#759)
- Linux: `gt3r-linux-arm64-vr.AppImage` for the Steam Frame and other arm64 devices, in VR or on a screen (#725), and `gt3r-x86_64.AppImage` beside the x86_64 archive (#755)
- The game's own file browser for discs, saves, mods and music, in VR and where the system's file window can't open (#725)
- PC VR: the computer's window is centered where your head looks (Settings → VR → Window view centered) (#742, from an idea and code by @NMabel)
- Video export (#754):
  - The video's length matches its sound, and 8 samples is a new choice
  - Depth of field blurs as much as the replay does
  - A name already taken gets `-2`, `-3`; a tap on the progress panel stops the export
- Photos and video exports blend motion blur and depth of field in linear light, so highlights stay bright (#744, thanks @gtpdz)

## Faster

- Races and menus take less GPU and driver time, most of all on phones, tablets and integrated graphics (#743, #750, thanks @keylimesoda)
- Android: a PCSX2 texture pack in a picked folder is listed much faster at start-up (#726, reported by @thefirefox12537)

## Mods

- Mod events (#727, from ideas by @MrGarapablo):
  - `time_limit`: races that run for a set time, up to 255 minutes
  - `tires = dirt`: only cars with dirt tires enter, on any course
  - Both are in the Event creator
  - Event files made for GT4 Revisited load; limits GT3 doesn't have are left out
- The Mods screen lists each mod's events and races, with a warning for anything left out of them (#727)
- Mod cars with a tuner as their `maker` (NISMO, Spoon, MUGEN, Mine's, Tom's) carry the tuner's name and are sold at its maker's dealer (#728, #734, suggested by @MrGarapablo)
- Mod cars with an unknown `maker` are sold at their donor's dealer, with a warning on the Mods screen (#728)
- How-tos: [Modding guide](https://github.com/matt-pulsipher/GT3-revisited/blob/master/docs/MODDING.md) (Adding events, Adding cars) and [Input guide](https://github.com/matt-pulsipher/GT3-revisited/blob/master/docs/INPUT.md) (replay controls)

## Fixes

- Lamp glows and the sun's glare fade smoothly behind posts, trees and buildings; cars hide the sun, and light passes through fences and leaves (#731, thanks @gtpdz; #736)
- Distant textures that share one picture, such as guardrails, no longer show seams or flipped edges (#733, thanks @keylimesoda)
- No more light and dark sawtooth bands on some cars' glass with per-triangle reflections (#732, thanks @keylimesoda)
- Movies: no more combing in the Tokyo-Geneva ending and parts of the Concept openings (#752)
- Screens close in a safe order when the game ends or the disc changes (#770)
- Crash logs list the last screens, menu pages and races, and the render scale (#738, thanks @aozerbe; #745)

## Online

0.9.7 plays online with 0.9.0 to 0.9.6. Players join hosts on their own version line (0.9.x with 0.9.x).

- A lobby whose host drops off the relay for a while comes back under the same code (#767, thanks @sxdot)
- Long-lived lobbies no longer fill up with the relay channels of players who left (#768, thanks @sxdot)

## For developers

- `--benchmark <replay>` measures a replay frame by frame and writes the result as JSON; `GT3R_PROFILE=1` logs where each frame's time went (#748, thanks @aozerbe)
- Tests run in parallel (`gt3r_tests -j auto`), and CI builds are cached (#723)
- Nightly builds always take the newest commit on `master` (#765); scripted runs on macOS no longer hang after a killed run (#756)
- Engine work that [GT4 Revisited](https://github.com/matt-pulsipher/GT4-revisited) uses: off-screen particles (#729), models uploaded in steps (#740) and smoother cut-out edges (#753), all thanks to @gtpdz; smoke blending (#735); the optional lighting in VR (#769)

## Thanks

Code in this release: @aozerbe, @gtpdz, @keylimesoda, @NMabel and @sxdot. Ideas and reports: @MrGarapablo and @thefirefox12537. Thank you also to everyone who tested the nightly builds and reported problems.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-x86_64.AppImage` or `gt3r-linux-x86_64.tar.gz` |
| Steam Frame and other arm64 Linux | `gt3r-linux-arm64-vr.AppImage` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

# GT3 Revisited 0.9.6

GT3 Revisited 0.9.6 adds H-pattern shifters and a clutch pedal, point-to-point races in mod events, automatic car detail, join links for online battles, and much lighter high-detail mod cars.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- H-pattern shifter: drive the gearbox from a wheel's gated shifter, or any buttons standing in for one (Settings → Controls, the race controls' H-pattern shifter rows) (#683, thanks @sxdot):
  - Gear 1 to Gear 7 and Gear R controls, unbound until you bind them
  - A gate takes you straight to its gear (2nd to 5th in a tenth of a second); a gate above the car's top gear selects the top gear
  - Neutral keeps the gear you are in, so a tapped button works as a gate; Gear R holds reverse while it is held
  - MT only; replays record the shifts like any others
- Clutch pedal: work the clutch yourself in MT, from a wheel's clutch pedal, a trigger or a button (Settings → Controls, Clutch; unbound until you bind it) (#687, thanks @sxdot):
  - Fully pressed, the clutch is open: shift without the throttle cut and blip
  - Partly pressed, it slips and eases in as the engine comes to speed; let out with too few revs, it holds the engine at idle, so the car never stalls
  - Clutch starts to grip at and Clutch fully engaged at set the take-up range on the pedal's travel
  - Clutchless shifts still work; replays keep the pedal
- Expert mode: Grid shuffle (Settings → General → Expert mode), for GT Mode races and arcade Single Race (#673, thanks @19WAS85):
  - The grid is drawn at random, with you near the back (16th of 20), so identical cars no longer line up in rows and race as a pack
  - One draw per attempt: the pre-race entry list shows the grid you start on, and a retry draws again
  - Kept with each save, shown on the pre-race Expert panel
- Car detail in races (Settings → Display) (#679, #680, #709, thanks @gtpdz):
  - Original: GT3's own rule, by each car's size on screen against the course's limit, so a zoomed trackside camera shows the near model; the followed car keeps each level twice as far
  - High: more cars keep their sharpest model and showroom rims while your device holds 60 fps; slow frames give the detail back at once, and the dynamic resolution takes over when that is not enough
  - Full: every car at its sharpest, however far away (the default on computers; High on phones and tablets)
  - Photo mode and video export always draw every car in full detail
- Join links: `gt3r://join/<code>` opens Online battle and joins that session, from a browser, a chat or a Discord bot's page (#691, thanks @sxdot):
  - The game starts if it isn't running; a game already running takes the link (asking first if it is in another session)
  - `?server=host:port` joins through that relay server for this session only
  - Registered on Windows, macOS and Linux at each start
- Sound (Settings → Audio) (#694, thanks @sxdot):
  - Sample interpolation: PS2 (Gaussian, the default), Cubic or Sinc (the clearest at high revs, about 4x the mixing work; Cubic on slower phones)
  - Sound voices: 46 (the console's) up to 256
- Touch controls: a REAR button on the driving layout to look back; it has its own place in the layout editor (#715)

## Mods

- Mod events: point-to-point races, from a start point to a finish point instead of laps (#713, thanks @sxdot):
  - `section = true` with `section_start` and `section_finish` as shares of the lap, in a race of an event file
  - The grid lines up two by two behind the start; each car finishes where it passes the finish point
  - The mini-map marks the start (green) and the finish (chequered); replays keep the section
  - The Event creator: a Laps / Point to point row, and the course map to place both points with a tap; the race list shows the sprint's length
- Mod cars: lighting and reflection per material, the way GT3's own cars hold them: a `[material.<name>]` section sets `ambient`, `diffuse`, `specular`, `emission`, `shininess` and the reflection's weight for every material whose name contains `<name>` (#708, thanks @deepforestfish)
- Mod cars: a body made in a 3D program (a plain glTF) looks like a disc car of the same color: its colors are read as glTF's linear ones (a picked red no longer comes out much deeper), and its lighting and reflection defaults are measured from the disc's 242 cars (#714)
- Mod cars: two additions to `[lamps]`: `ring` makes one lamp a ring of bars (halo rings), and `glow 1` gives a tail lamp the glow of head and brake lamps (side markers, LED running lights) (#705, thanks @sxdot)
- Mod cars: levels of detail for `.glb` bodies (#695, thanks @keylimesoda):
  - Your own `LOD 0`, `LOD 1` and `LOD 2` nodes in the file
  - Or Generate LODs for mod cars (Settings → Display, off by default): simpler levels made as a detailed body loads
- Detailed mod cars (150K to 640K triangles, 2K to 4K textures) load faster with about half the memory: a 640K-triangle car's loader peak went from 2.8 GB to 1.3 GB (#693, thanks @keylimesoda)
- Texture compression (Settings → Display, off by default): large mod textures (512 pixels and up) in a quarter of the video memory; the disc's own textures are left as they are (#696, thanks @keylimesoda)
- Exports: a disc car saved as glTF (the car viewer's export, `gt3tool model --gltf`) loads back as a mod car's body as the same car, with its reflection passes, its windows and its ride height (#712)
- How-tos: [Modding guide](https://github.com/matt-pulsipher/GT3-revisited/blob/master/docs/MODDING.md) (Levels of detail, Material settings, Lamps, Adding events) and [Input guide](https://github.com/matt-pulsipher/GT3-revisited/blob/master/docs/INPUT.md) (Clutch pedal, H-pattern shifter)

## Fixes

- Expert mode: QUALIFY runs the race's whole field with more than five opponents, and your time sets your place on the grid (#684, thanks @Alejandro-Suarez-Rincon)
- Dynamic resolution steps down on devices whose slow frames never wait for the GPU (an Adreno 650 tablet now holds 60 fps) (#690, thanks @gtpdz)
- Scenery that swaps a far model for a near one no longer flickers (#704, thanks @gtpdz)
- Billboards: softer edges on trackside foliage and spectators (#703, thanks @keylimesoda)
- Controllers: a USB controller that glitches comes back, to the same player (#699)
- A crash when the default sound output changed (Linux, PipeWire) (#672)
- Android: the log names the sound device's setup, for audio reports (#677, thanks @JeffVc06)

## Online

0.9.6 plays online with 0.9.0 to 0.9.5. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

# GT3 Revisited 0.9.5

GT3 Revisited 0.9.5 lets you build GT3 courses: edit a course in Blender, turn it back into the game's own course file, and add it to the game as a mod. It also adds Expert mode with your own race rules, more responsive triggers, and a Discord Join button for online battles.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Expert mode (Settings → General): your own rules for GT Mode and arcade Single Race, kept with each save (#649, thanks @19WAS85):
  - Race length: 2x, 4x or 8x the laps
  - Tire wear: on in every race, 1x to 4x as fast
  - Opponents: 6 to 31, for fields of up to 32 cars
  - Catch-up: off, so cars far ahead no longer slow down for you
- Online: Discord shows a Join button and invites for online battles, with an option to show the join code
- Online: launch an online battle from the command line: `--host` starts a session and prints its join code, `--join <code>` joins one
- Camera creator: a Roof camera that fits every car, with sliders to move it (idea from @19WAS85)
- Touch controls: a ghost button in time trials, free runs and license tests (thanks @gtpdz)
- The log lists the display and graphics settings, for performance reports

## Mods

- Course authoring: `gt3tool course-import` turns a course exported to .glb and edited in Blender back into a course file, moving parts and color animations included
- Edited course textures go back into the course file, and pictures larger than it holds load at full size as texture pack pictures
- The course converter warns when a course passes the PS2's limits, and still writes it
- New courses: a mod can add courses of its own, next to the disc's in custom races and the Event creator, with their own names, logos, maps and pictures (#651, thanks @sxdot)
- A mod with only a `courses/` folder installs as a mod, from a folder or a .zip
- Mod cars: a car with its own body sets where its head, tail and brake lamps glow (`[lamps]`)
- `gt3tool car-lamps` prints a disc car's lamps, to start a mod car's `[lamps]` from
- How-tos: [Modding guide](https://github.com/matt-pulsipher/GT3-revisited/blob/master/docs/MODDING.md) (Adding courses, Back to a course file, Lamps)

## Fixes

- Controllers: a smaller trigger dead zone for gas and brake, so light throttle and trail braking respond (2 % of travel, was 12 %)
- Car reflections: tail lamps under clear covers (Altezza RS200 and others) shine as in the original
- Car reflections: no more light patches over grilles and cut-outs (RSX, Corvette C5-R, R390 and others)
- Touch controls: moving a corner block next to a control no longer freezes the game

## Online

0.9.5 plays online with 0.9.0 to 0.9.4. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

# GT3 Revisited 0.9.4

GT3 Revisited 0.9.4 adds mouse steering on computers, sells a car's stock wheels at the wheel shop, and installs PCSX2 texture packs straight from their .zip files.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Controls: Mouse steering on computers, with an optional mouse throttle and brake (#625, thanks @Alejandro-Suarez-Rincon)
- PAL: the Opel and Vauxhall dealers in every European language (#633)
- Car database: put a car's stock wheels on sale at the wheel shop
- Mods: a .zip of PCSX2's texture folders installs as texture packs (#616, thanks @sxdot)
- Mods: exported disc rims load back as mod wheel rims
- Memory cards: 16, 32 and 64 MB card images are read

## Fixes

- Normal-car events accept stock cars on sports or racing tires (#620, thanks @apex-late)
- Arcade races: the HUD's back panels are no longer black after the menus (#636)
- License FAIL screen: the darkened picture of the original (#599)
- Arcade car page: the whole page blurs behind the step buttons, as in the original (thanks @apex-late)
- Touch controls: the camera button no longer pauses the race when tapped near its edge
- Scenery beside the camera no longer flashes white
- Started from a launcher, the game uses the launcher's data folder and leaves updates to it

## Online

0.9.4 plays online with 0.9.0 to 0.9.3. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

First launch on each platform: [Installing](https://github.com/matt-pulsipher/GT3-revisited#installing).

Verify downloads with `SHA256SUMS` or `gh attestation verify <file> --repo matt-pulsipher/GT3-revisited`.

GT3 Revisited is MIT-licensed. *Gran Turismo* is a trademark of Sony Interactive Entertainment; this project is not affiliated with or endorsed by Sony or Polyphony Digital.

**Full Changelog**: https://github.com/matt-pulsipher/GT3-revisited/compare/v0.9.3...v0.9.4

# GT3 Revisited 0.9.3

GT3 Revisited 0.9.3 adds video export to replays, default driving aids for new cars, and loads PCSX2 texture packs directly.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Replays: Video export to MP4 or PNG frames, with sound, motion blur and a choice of size and shutter angle (#570, #578, thanks @gtpdz)
- Replays: Film 448p / 720p picture, a live pre-rendered-movie look with motion blur and depth of field (#589, #600, thanks @gtpdz)
- Settings: a General tab first, with default ASM and TCS for newly bought cars (#252)
- Mods: PCSX2 texture packs load from their own folder, with no conversion or dump needed (#605, #608, thanks @sxdot)
- DualSense: the throttle trigger's buzz holds steady at the edge of grip, with its own Throttle buzz setting

## Performance

- Races load sooner: the menus build the chosen course ahead (thanks @takamorita)
- Races and menus: fewer full-screen copies per frame (#601, #602, thanks @takamorita)
- Menus: the next page's layouts decode during the fade (thanks @takamorita)

## Fixes

- Ghost cars look like the original's (#591, thanks @gtpdz)
- Car reflections: no more flicker on Adreno GPUs with MSAA, and even reflections across windshields like the Zonda's (#590, #607, thanks @gtpdz)
- Textures: fewer seams at picture edges (#594, thanks @gtpdz)
- Opponents in mod cars sit on the mod car's own wheels (#542)
- Quick race: mod events keep their own grid order and your place (#569)
- Concept: Game Status shows prize cars and presents as given (#571)
- In-car view: the speedometer needle passes over the odometer, as in the original
- The day counter stays in place when a popup opens (#604)
- Menus and race exits end their fades on a black frame (thanks @takamorita)
- A stray Cross press in the menus no longer steps the frame back (thanks @apex-late)

## Online

0.9.3 plays online with 0.9.0, 0.9.1 and 0.9.2. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

First launch on each platform: [Installing](https://github.com/matt-pulsipher/GT3-revisited#installing).

Verify downloads with `SHA256SUMS` or `gh attestation verify <file> --repo matt-pulsipher/GT3-revisited`.

GT3 Revisited is MIT-licensed. *Gran Turismo* is a trademark of Sony Interactive Entertainment; this project is not affiliated with or endorsed by Sony or Polyphony Digital.

**Full Changelog**: https://github.com/matt-pulsipher/GT3-revisited/compare/v0.9.2...v0.9.3

# GT3 Revisited 0.9.2

GT3 Revisited 0.9.2 adds a photo mode to replays and a new online lobby, and loads races faster again.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Replays: Photo mode, with a free camera, motion blur, depth of field and PNG saving (#467, thanks @gtpdz)
- Online lobby: redesigned around the grid, race rules, your car and the session (#540, thanks @sxdot)
- Event creator: Catch-up, Grid order and Your place for each race

## Performance

- Races load faster: each car and course part is read and built only once (#455, thanks @takamorita)
- Races: fewer slow frames, as the music position no longer waits for the audio mix (thanks @takamorita)
- Windows: builds compile in parallel

## Fixes

- Race sound: a fitted muffler or turbo kit changes the exhaust note, for player 2 and opponents too (#541)
- Textures no longer show streaks from the picture beside them (the Alto Works' roof stripes)
- Mods: .zip files with names that aren't UTF-8 install, and a failed install no longer closes the game

## Online

0.9.2 plays online with 0.9.0 and 0.9.1. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

First launch on each platform: [Installing](https://github.com/matt-pulsipher/GT3-revisited#installing).

Verify downloads with `SHA256SUMS` or `gh attestation verify <file> --repo matt-pulsipher/GT3-revisited`.

GT3 Revisited is MIT-licensed. *Gran Turismo* is a trademark of Sony Interactive Entertainment; this project is not affiliated with or endorsed by Sony or Polyphony Digital.

**Full Changelog**: https://github.com/matt-pulsipher/GT3-revisited/compare/v0.9.1...v0.9.2
