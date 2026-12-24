# Medal of Honor: European Assault — PC Port

<a href="https://recomplauncher.com/game/moh-europeanassault-pc-port"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**Version 0.9.4-beta** · Windows 10/11 64-bit · unofficial fan project, made with [Claude Code](https://claude.com/claude-code)

A native Windows port of *Medal of Honor: European Assault* (Xbox), made by **statically
recompiling** the game's own program (`DEFAULT.XBE`) into a PC executable — this is not an emulator, the
game's own code runs as native x86‑64.

> Not affiliated with, endorsed by or sponsored by Electronic Arts. *Medal of Honor* and *European Assault*
> are trademarks of Electronic Arts Inc. **The game itself is not included — you need your own copy.**

**[⬇️ Download the latest release](../../releases/latest)** — see [Install](#install) below. · [العربية](#بالعربية)

## Online multiplayer

The port includes **internet and LAN multiplayer**. Each player gets a full-screen view on their own device. Online play is experimental. Use the same online build on every device and dedicated server, and install your own USA Xbox game files.

| Connection | Host | Join |
| --- | --- | --- |
| LAN (2–4 players) | **Online → LAN → Host → Host Game** | **Online → LAN → Join**, then select the host or enter their LAN IPv4 address. |
| Dedicated (2–4 players) | **Online → Dedicated → Host → Start Server** | **Online → Dedicated → Join**, then enter the server’s public IPv4 address when connecting over the internet. |

LAN hosting starts a server in the background. With two or three players connected, select **Host Game** again to start. At four, setup begins automatically. LAN play requires no internet connection or port forwarding.

In-game Dedicated hosting opens four slots by default. Wait for friends or select **Start Server** again with two or three players to begin setup. A full lobby starts automatically. Use **Settings → Max players** to lower the limit. A standalone server still uses the Players setting in lan_server.ini.

Automatic discovery only finds servers on your local network. For internet play, the dedicated server needs to be reachable on **UDP 27963** and **TCP 27962**.

The host picks the map and rules. Each player chooses their own character. Press **Tab** or **Back/Select** on a controller to toggle the scoreboard. For local play on one PC, choose **Splitscreen**.

See the [network guide](source/mygame/NETPLAY.md).

## What's new in 0.9.4-beta

<!-- 0.9.4 en -->

Special thanks to two friends of this project:

- **jaygee241** found the bands round small bright objects and reported small objects and far scenery vanishing. Both are fixed.
  Jaygee also suggested the better raindrops on the screen and the weapon, and inspired the new weapon reflections.
- **skulletan** made the pictures and gave the ideas for the new mouse cursors and the Airborne hit marker, and gave the idea for the
  ring stamina bar.

Thank you also to everyone who opened an issue or sent a crash report.

`F1` opens the settings in the game. Almost every setting below is in the launcher too.

### Play the campaign together, on one PC

<p align="center"><img src="media/m094_coop.gif" width="85%" alt="Player 1 on top, player 2 below"><br><sub>Player 1 on top, player 2 below. <a href="media/m094_coop.mp4">full-quality video</a></sub></p>

The original game has no campaign co-op. Now two players can play it in split screen.

- Player 1 uses the keyboard and mouse on the top half, player 2 a gamepad on the bottom half.
- Each player has their own HUD, crosshair and field of view.
- You see your teammate's full character, animations and weapon, with a name above the head (**Co-op names**).

F1 > Controls > **Co-op campaign**, then **Apply and restart**. Off by default.

### Much easier to install

- **Setup** (recommended, about 125 MB): choose a folder and press *Install*. Run it on an older copy to update it: your settings, saves,
  game files and own mods stay. It can also remove the port again.
- **ZIP** (about 320 MB): unzip and play, as before. Setup is smaller because it keeps the sounds and the new tree pictures at high
  quality instead of bit for bit. The ZIP has the originals.

- **Install from ISO:** the launcher takes the game files straight from the disc image of your own copy. Press **INSTALL FROM ISO**, drop the
  file on the window, or put it next to `Launcher.exe`. Full images and trimmed XISO images both work. It needs about 1.8 GB of free
  space. The ISO is only read, and you can delete it afterwards. The game itself is not included.
- Works with [RecompLauncher](https://recomplauncher.com/game/moh-europeanassault-pc-port). The game and the launcher have their own icons.

### Smoother and more stable

- **Fixed: black ground and very low frame rates after several missions in one session.** Memory of a finished mission is now given
  back and used again. Seven missions in a row were tested with no growth and no drop.
- Fixed: a crash in crowded missions with Keep corpses on.
- The processor and the graphics card do much less work for the same picture, so busy scenes hold their frame rate better.
- Faster loading. **Shader preload** (on by default) makes shaders ready while the logos play, so there is less stutter in new places.
- Fixed: parts of the level popping in when you turn round quickly, and buildings, fences and poles flickering about 50 m away.
- **Draw distance** now also reaches small things and far buildings: poles, wires, fences.

### A new look

<p align="center"><img src="media/m094_winter.gif" width="85%" alt="All strengths of Snowfall, changed live in the F1 menu"><br><sub>All strengths of Snowfall, changed live in the F1 menu. <a href="media/m094_winter.mp4">full-quality video</a></sub></p>

- **Winter missions** (Russia and Battle of the Bulge): falling snow, wind, visible breath, and footprints pressed into the snow.
  **Snowfall** has seven strengths, from flurries to whiteout, plus Dynamic.
- **Trees:** many more of them in Russia, and new sharper tree pictures in Russia and the Ardennes.

<p align="center"><img src="media/m094_weapon_light.gif" width="85%" alt="The highlights move as you turn"><br><sub>The highlights move as you turn. <a href="media/m094_weapon_light.mp4">full-quality video</a></sub></p>

- **Weapon Lighting** is new, in all 11 campaign missions. Highlights from lamps, fires, gunshots and the sun move over the metal as you turn,
  and walls block them. Low, Normal and High use up to 3, 9 and 15 lights.

<p align="center"><img src="media/m094_rain.gif" width="85%" alt="Raindrops on the screen and the weapon"><br><sub>Raindrops on the screen and the weapon. <a href="media/m094_rain.mp4">full-quality video</a></sub></p>

- **Real raindrops** on the screen and the weapon: they bend the picture, slide, merge and leave trails.
- **Weapon blood**, **Weapon dust** and **Weapon rain** are now three separate settings.

- **Sky** (off by default): drifting clouds, sun, moon and stars. **Sky planes:** fighters, formations and anti-aircraft fire above the battle.
- **Ambient occlusion** (on), and **Contact shadows**, **Specular surfaces** and **Parallax** (off by default): softer corners, shadows
  under objects, sunlight on surfaces and real depth in walls and ground.
- **Lens flare**, **Starburst**, **Light dazzle** and **Lens dirt**, each from 0 to 200%. **Explosion light:** a blast lights up the world round it.

- **Motion blur**, seven **Screen filters** (film grain, a 1940 newsreel and more), and Gamma / Contrast / Brightness / Saturation.

<p align="center"><img src="media/m094_bloom_before.jpg" width="48%" alt="The bands round small bright objects: before (left), after (right)"> <img src="media/m094_bloom_after.jpg" width="48%" alt="The bands round small bright objects: before (left), after (right)"><br><sub>The bands round small bright objects: before (left), after (right)</sub></p>

- Fixed: vertical bands round small bright objects in the dark. The game's own glow caused them, and it is now off.

### New ways to fight

<p align="center"><img src="media/m094_airstrike.gif" width="85%" alt="Air strike"><br><sub>Air strike. <a href="media/m094_airstrike.mp4">full-quality video</a></sub></p>

- **Air strike:** aim at a place and press **V**. Holt takes out his radio and calls headquarters, and a plane bombs the mark. It can destroy
  tanks. One call, ready again after a minute and a half.

<p align="center"><img src="media/m094_killcam.gif" width="85%" alt="Kill camera"><br><sub>Kill camera. <a href="media/m094_killcam.mp4">full-quality video</a></sub></p>

- **Kill camera:** the camera flies beside the enemy you hit, in slow motion. Off / Long shots / Every kill (default), and you choose how often.

<p align="center"><img src="media/m094_deadeye.gif" width="85%" alt="Dead Eye"><br><sub>Dead Eye. <a href="media/m094_deadeye.mp4">full-quality video</a></sub></p>

- **Dead Eye** (Gameplay > **Adrenaline mode**, off by default): time slows down, you mark your targets, then your soldier fires at each in turn.

<p align="center"><img src="media/m094_thirdperson.gif" width="85%" alt="Third person"><br><sub>Third person. <a href="media/m094_thirdperson.mp4">full-quality video</a></sub></p>

- **Third person** (off by default): a camera over the shoulder, with your soldier holding the weapon you carry. **F7** switches it.
- **Player body** (off by default): look down and see your own chest and legs.
- **Moving and aiming:** slide (crouch while sprinting), walk in the scope, reload while aiming, lean at corners by yourself (**Auto lean**) and rest
  the gun on cover (**Weapon mounting**). Sprint while crouched or prone and the soldier stands up and runs.
- **Snipers:** the scope sways with your breathing. Hold **Left Shift** (or press the right stick) to hold your breath.
- **Heal animation:** a morphine syrette or a bandage, depending on your health.
- **Fire mode** for automatic guns: Auto / Burst / Single, key **B**.
<p align="center"><img src="media/m094_smoke.gif" width="85%" alt="Smoke grenade"><br><sub>Smoke grenade. <a href="media/m094_smoke.mp4">full-quality video</a></sub></p>

- **Off by default, try them:** Smoke grenades, Armor, Manual reload, stronger Weapon recoil, Weight (what you carry slows you down), Friendly fire,
  Health regen, and Combat messages (low ammo, hurt, and a slow-motion melee counter).

### All weapons in every campaign mission

With the Map editor you can place all 23 weapon and grenade pickups in any of the 11 campaign missions, with their animations and sounds.

First prepare the missions in the launcher: **Advanced > All weapons in every mission**, all of them or one by one. They are made from your own game
files in a few seconds, without internet, and take about 30 MB per mission. Your original files are not changed.

> The Map editor is still **experimental** and off by default. The weapon preparation was made and tested with the USA version. A European
> copy may have different mission files: the launcher then says so and changes nothing.

### Blood and battlefield

- **Blood style:** Game / 3D / Blood mist, with amount, size and pattern.
- Blood runs down walls (**Blood flow**) and spreads under bodies (**Blood pools**). Stains are darker and more natural.
- **Dismemberment** (off by default), with **Gibs** for close explosions.
<details><summary>Show the video (gore)</summary>

<p align="center"><img src="media/m094_dismember.gif" width="85%" alt="Dismemberment"><br><sub>Dismemberment. <a href="media/m094_dismember.mp4">full-quality video</a></sub></p>

</details>

- **Keep corpses** is fixed and no longer experimental: bodies stay when you walk away, up to **Unlimited**. Off by default.
- Fixed: blood on walls and floors vanishing while the camera moves.

### Sound

- **HRTF** (off by default): with headphones you hear whether a sound is in front of you or behind you.
- **Echo** follows the size of the room, and **Bullet whiz** lets you hear bullets that pass close to your head.
- **Holt voice:** Holt shouts his orders to the squad.
- Fixed: spoken lines that went missing during fights.

### HUD, crosshair and controls

- **Customize HUD:** move, resize, fade or hide each part of the HUD. With **Auto** the whole HUD shows itself only when you need it.
- **Crosshair system:** Original, Game (other shapes) or Free (your own shape, size and colours; it follows the barrel).
- New mouse cursors and hit markers, a ring stamina bar, squad marker shapes and colours, and a warning over enemy grenades.
- The pickup prompt shows a picture of the exact weapon on the ground. **Pickup glow** replaces the floating icons.
- A separate **FOV (ADS)** for aiming, and an **Aim assist** setting.

### Menus and launcher

- **Search** all settings in F1 and in the launcher (**Ctrl+F**), in English and Arabic.
- 72 more settings and 4 more keys in the launcher, and sliders for settings with many values.
- **Menu animations:** Original / Fast / Instant. **Pause when unfocused** stops the game while you are in another window.

### Weapon balance

- .45 Auto, Thompson, MP40, PPSh, StG and BAR shots lose damage with distance: full damage up to 20 m, down to half at 60 m and beyond.
- Magazines match the real guns: Thompson 30, Lee-Enfield 10, shotgun 5, MG42 250. Mounted MG42 guns have a limited belt.
- Medkits heal a random 20 to 50% of your health, and work at once if you pick one up while hurt.

### For mod makers

- Material maps for world surfaces: height, normal, roughness, metallic, emissive and gloss. See `mods\README_PBR.txt`.
- Texture and sound dumps are sorted by level.
- `mods\textures` is now empty and only for your own pictures. They win over the port's own files, which moved to `mods\recomp`.

### Smaller fixes

- The StG44 could play the firing animation without firing a bullet.
- A weapon you picked up could stay drawn under you.
- "Restart" in the settings closed the game for good when two copies were open.
- Friendly soldiers removed by the mission no longer disappear in front of you.
- **Corpse fix (60 Hz physics)** no longer makes tanks far too fast.

<!-- /0.9.4 en -->

## Older versions

<details>
<summary><b>What was new in 0.9.3-beta: map editor, blood stains, ultrawide, free camera</b></summary>

The biggest release so far: a **map editor**, a new **weapon lighting** system, blood stains, an ultrawide view, a free
camera, many gameplay options and tools to find crashes.

> ⚠️ **The Map editor is EXPERIMENTAL.** It is off by default and still in testing. It may show bugs, and in rare cases it
> can crash or freeze the game, especially with many placed soldiers or when changing levels. Your edits are saved per level
> in `mods\maps\`; if a level misbehaves, turn the editor off or delete that level's file. Please report problems on
> GitHub Issues with `play_log.txt` and `crash.txt`.

### Map editor (experimental)

<p align="center"><img src="media/m093_mapeditor.gif" width="85%"><br><sub><a href="media/m093_mapeditor.mp4">full-quality video</a></sub></p>

Turn it on in Recomp Settings (F1) > Mods and tools > Map editor, press **Insert** for the free camera, then **Numpad 0** for
the editor window.

- **Characters:** drag any German or Allied soldier type into the world. It lands where the mouse points, on the floor or on top
  of a crate. A translucent stand-in shape follows the mouse while you drag.
- **Props:** drag the pickups the level knows (medkit, ammo, documents, the level's weapons). They glow and can be picked up.
- **Zones:** your own spawn zones. Pick a soldier type, set soldiers per wave, radius, waves and wake distance, then drag "New
  zone" into the world. Soldiers are born inside the ring and walk around in it; the next wave comes after you leave and come back.
- **Delete:** a short right click removes the soldier, prop or zone under the pointer (hold the button to look around).
- Placed soldiers stay where you drop them and still fight, take cover and throw grenades. Up to 16 living editor soldiers.
- Everything is saved per mission in `mods\maps\<level>.txt` and comes back at mission start and after a restart. The
  **Edits: On/Off** button starts a level as the game made it without deleting your file.

*Known limits:* 16 living soldiers at most; no prop rotation; no weapons from other levels; zones cannot be edited after
placing; rings show through walls; soldiers can be born inside crates; the drag preview is a shape, not the real model; the
level's own pickups cannot be removed; window text is English only; not in the launcher yet.

### Weapon lighting

<p align="center"><img src="media/m093_weaponlight_on.jpg" width="49%"> <img src="media/m093_weaponlight_off.jpg" width="49%"><br><sub>Left: on (rain and blood on the gun and hands). Right: off.</sub></p>

Recomp Settings (F1) > Effects > **Weapon lighting**: Off / Low / Normal / High / Extreme. The gun and hands get directional
light and reflections from the scene (a lamp on your right lights the right side of the gun), plus dust after explosions,
blood splatters when you are hurt and animated rain drops. No fps cost: only the weapon's own pixels are touched.

### Blood stains

<p align="center"><img src="media/m093_blood_stains.gif" width="85%"><br><sub><a href="media/m093_blood_stains.mp4">full-quality video</a></sub></p>

Hits leave blood on walls and floors, deaths leave a pool. Drawn from your own blood pictures, tinted by the Blood colour
setting, in every level. F1 > Effects > **Blood stains** (Off / Low / Normal / High) and **Stain limit**.

### Weapon feel

<p align="center"><img src="media/m093_gunsway_off.gif" width="48%"> <img src="media/m093_gunsway_on.gif" width="48%"><br><sub>Gun sway: off (left), on (right). Strength 1 to 5.</sub></p>

The weapon has weight: when you turn the camera it lags behind and catches up with a small swing.

<p align="center"><img src="media/m093_sprint_pose.gif" width="85%"><br><sub><a href="media/m093_sprint_pose.mp4">full-quality video</a></sub></p>

**Sprint pose:** while sprinting the weapon is carried across the body and swings with your steps. Firing or aiming brings it
back at once.

<p align="center"><img src="media/m093_scope_sway.gif" width="85%"><br><sub><a href="media/m093_scope_sway.mp4">full-quality video</a></sub></p>

**Scope sway:** under a quarter of your health, the aim in a scope moves in a slow wave.

### Hit marker and explosions

<p align="center"><img src="media/m093_hit_marker.gif" width="85%"><br><sub>A white X when you hit an enemy, a red X when you kill him. <a href="media/m093_hit_marker.mp4">full-quality video</a></sub></p>

<p align="center"><img src="media/m093_explosion_normal.gif" width="48%"> <img src="media/m093_explosion_x4.gif" width="48%"><br><sub>Explosion size: Normal (left), x4 (right). Options: Normal / x1.5 / x2 / x3 / x4. Damage and radius are unchanged.</sub></p>

### Free camera

<p align="center"><img src="media/m093_freecam.jpg" width="85%"></p>

Press **Insert** in a mission to leave the soldier and fly anywhere (W A S D, mouse, Space / C up and down, Shift faster,
Ctrl slower). The world stands still by default, or keeps running if you choose.

### More new things

- **Enemy grenades:** enemies who shoot at you now throw grenades (Gameplay > Enemy grenades: Low / Medium / High). The original
  game never made enemies throw them in the levels we tried.
- **Ultrawide:** F1 > Video > **Aspect ratio** (4:3 / 16:9 / 21:9 / Auto, restart). The view grows sideways, the HUD goes to
  the screen edges, menus stay 16:9.
- **Damage mode** (Normal / Low damage): pistols and machine guns need 7 hits to kill, heavy rifles one head shot or two body shots.
- **Cheats tab** (launcher and F1): unlimited ammo, invincible, suicide, unlock all missions (your save is not changed), super
  accuracy, squad mates (Normal / Tough / Weak).
- **Auto switch weapon:** Off / Empty magazine / Out of ammo.
- **Grenade macro:** hold the grenade control to take it out and pull the pin, release to throw; your gun comes back after.
- **Mouse wheel = change weapon** (in a scope it still zooms).
- **Pain sounds and breathing** with your own WAV files in `mods\sounds\`, no fps cost.
- **HUD:** a vertical stamina bar, a fourth RUN icon, sharper stance icons, 5 gamepad icon styles (Xbox, Xbox 360, PS2/PS3,
  PS4, PS5), and 17+ HUD elements you can hide one by one.
- **Stereo sound** (Audio): Original or Mono. *If a sound seems to fade or vanish when you turn to one side, switch it to Mono.*
- **Heavy rifle aiming fix** (Gewehr, M1 Garand, scoped rifles and others) at high fps.
- **Texture mods:** BC7, BC4 and BC5 DDS files now work.
- **F1 menu** reorganised into categories, movable and resizable; the mouse wheel scrolls it.
- **Menus with the mouse:** the campaign and mission map screens now follow the pointer; the wheel zooms the first scope of a level.
- **Fixed:** stutter on entering a level with very large texture packs; a crash when entering a new level; dead bodies flung in
  the air at high fps (optional **Corpse fix (60 Hz physics)**, off by default, it can freeze the game).

</details>

<details>
<summary><b>What was new in 0.9.2-beta: Karabiner through the scope, automatic fire speed</b></summary>

A small fix release for three things players reported:

- **Karabiner 98k now hits through the scope too.** 0.9.1 fixed hip fire; with the scope up the bullet still left the
  barrel off the crosshair at high frame rates. Scoped shots now follow the camera exactly, like hip fire.
- **Mouse wheel zooms the sniper scope.** While a scope is up, wheel up/down zooms in/out through the game's own zoom
  steps, the same as the arrow keys and the pad's D-pad (those still work).
- **Automatic fire speed** (new row in Recomp Settings and in the launcher): at 60 fps and above the MP40 and other
  automatic weapons fired about 1.6 times faster than the game was played at 30 fps. Choose **Fast** (the game's own
  speed at your frame rate), **Normal** (the 30 fps pace, the new default), **Slow** or **Slowest**. It only touches
  automatic weapons, never the Karabiner or pistols. Known limit: the game fires its bullets in pairs, so the pace is
  per pair.

</details>

<details>
<summary><b>What was new in 0.9.1-beta: faster, more options, AI tuning, open source</b></summary>

### Faster — measured, same PC, same settings

A/B test of the 0.9.0-beta executable against this one (RTX 4060, 165 Hz cap, same level, same route):

| | 0.9.0-beta | 0.9.1-beta | change |
|---|---|---|---|
| Median frame rate | 131 fps | **161 fps** | +23% |
| Slowest 10% of the time | 89 fps | **145 fps** | **+63%** |
| Median 1% low | 94 fps | **107 fps** | +14% |

In the heaviest places of the author's test (where 0.9.0 dipped to 80–125 fps) the new build stays above 150.
Gains depend on your PC; the busiest scenes gain the most. What changed inside:

- The whole game code is built with **profile-guided optimisation**, trained on real play.
- The cached **register and memory base addresses** are loaded once per function instead of before almost every memory
  access, in all 21,741 recompiled functions.
- The **game thread gets priority** in the emulated CPU lock: a worker no longer holds it for milliseconds (waits fell
  from 5–6 ms to under 1 ms per frame).
- Environment-variable lookups answered from a per-thread cache (they were hit on every frame).
- A **hitch watchdog** and a per-second `[FRAMES]` line in `play_log.txt` (frame times, lock waits) so a stutter can be
  traced from a bug report.
- The developer diagnostics (AI probes, shot and projectile logs, aim measurement) are **compiled out** of the player
  build, so they cannot cost a frame.

### Gameplay fixes

- **Karabiner 98k (and the whole fast-rifle class) now hits what the crosshair is on at 60 fps and above.** At high
  frame rates the game dropped the camera-kick term from the bullet's direction, so the bullet left about 2° too high
  and passed over enemies at range, while at 30 fps it was fine. The direction is now the same at every frame rate.
  It applies to the player's bullets with a fast muzzle speed (the Karabiner and rifles that share its class), not
  to machine guns or pistols. `RECOMP_AIM_FIX=0` turns it off.
- **Weapon mods:** the scanner no longer reads `mods\weapons\README.txt` as if it were a weapon file.
- **Grenade timer** (new, on by default, switchable): a small circle at the side of the screen counts down the seconds
  from the moment a grenade's pin is pulled or it is thrown.

### New options (in the launcher and in the in-game Recomp Settings, English and Arabic)

- **Enemy count (heavy, experimental)** — x2 to x5 times the enemies that spawn points create (reinforcements and
  respawns). Takes effect at the next mission load, can cost frames, and can be turned on or off **per difficulty**
  (Recruit, Veteran, Elite, Hero) with four extra switches.
- **Stamina bar** — a yellow sprint bar above the adrenaline meter that drains while you run; when it is empty you
  return to walking speed and it refills after a few seconds. Sprint speed, duration and recovery time are options.
- **Blood colour** — Original / Crimson (the new default) / Dark red / **Custom** with Hue, Saturation and Brightness
  rows and a colour square. The on-screen splatters keep their own colour.
- **Model detail** (level of detail for every model by distance): Game (the original) / Higher / Highest. Higher and
  Highest draw the better models farther away, so they can cost frames.
- **Replaced textures** — On/Off **while playing**, to compare the game's pictures with yours instantly. Press **F9** to switch it without opening the menu.
- **Dump textures** is now Off / PNG / **DDS**. DDS replacements are read by the port itself (uncompressed 24/32-bit
  and DXT1/3/5, old or DX10 header).
- **Rain master switch** — *Rain* (default **Off**); while it is off, the other four rain rows stay visible but greyed
  out. With it on, the default strength is Normal. Fog stays as the game has it.
- **Screen rain** default is now Off in the shipped settings.
- **Split-screen pads (experimental, local multiplayer)** — with it on, the keyboard and mouse control player 1 alone and
  each gamepad drives the next player (game ports 2 to 4), so the game's own multiplayer menu can be used on one PC.
  Off by default; takes effect after a restart.
- **Keep corpses (experimental, off)** — bodies stay on the ground. Soldiers may freeze or respawn doubled with it on.

### In-game menu and files

- **F1 opens Recomp Settings during play** and the game keeps running behind it. The panel is a window (62% × 78% of the
  game window) instead of a full-screen takeover; F1 or gamepad Y reopens it at once after closing. The pause menu is
  untouched. While the panel is up the game gets no input, and held keys are released when it closes.
- **Saves and the Xbox partition images now live in `xboxdata\`** next to the game instead of 4–5 GB of sparse files
  under `%LOCALAPPDATA%\xboxrecomp`. Old saves are copied over once (the old folder is left alone).
- The **menu language** of Recomp Settings follows the game language (English / Arabic).

### AI and difficulty tuning (text files, no game files)

- **`mods\ai\tuning.txt`**: per-difficulty **player max health**, **revives** (medkits) and **enemy damage**
  (`MaxHealth.Recruit/Veteran/Elite/Hero`, `Revives.*`, `EnemyDamage`), plus `EnemyCount`. See `mods\ai\README.txt`.
- **`mods\ai\defs.txt`**: override or scale any of the game's named float / int definition fields by name (CRC32 of
  the name) or hash, optionally for one call site only.
- Research notes shipped in the README of that folder: in this game the difficulty setting changes **only the player**
  (health 400/200/100/50, revives 2/1/0/0); enemy accuracy, reaction time and sight range are **not** exposed there.

### Open source

- The port's **source code is published** in [`source/`](source/) under the MIT licence: the port code, the launcher,
  the in-game settings screen, the tools used to find things in the game, and the xboxrecomp toolkit with this port's
  changes. The recompiled game code itself (machine-translated EA code) is not included; `gen_hand_edits.txt` lists every
  hand edit made in it. See [source/README.md](source/README.md).

### Other

- The launcher shows version 0.9.2-beta and compares itself with the newest GitHub release.
- The shipped `recomp_settings.ini` defaults: rain off, everything else as before.

</details>

## Ideas for later versions (not promised)

None of these has a date, and some may turn out impossible:

- More objects for the Map editor (crates, barrels, vehicles, mounted guns), turning them, and editing a zone after placing it.
- The Map editor window in Arabic.
- Soldiers that really use the game's cover.
- Higher-detail character models.
- Changing every setting while you play, without a restart.
- Blood pools that run down over an edge.

Online multiplayer supports human players only.

## Features

Read **[the full development story](PROJECT_STORY.md)** for how each of these was actually built — what
worked, what didn't, and the detours in between.

### Direct3D 11 rendering — widescreen, 4K, wider view, longer draw distance
Native 16:9, any resolution up to 4K, FXAA, anisotropic filtering — plus a field of view and a draw distance
far beyond the Xbox original, both adjustable live.
<p align="center"><img src="media/feature_renderer.jpg" width="85%"></p>

### Mouse and keyboard with native aim, auto-switching button icons
Native mouse-look (not a converted controller stick), full key rebinding, gamepad with rumble, and on-screen
prompts that switch automatically between keyboard, Xbox and PlayStation glyphs.
<p align="center"><img src="media/feature_controls.gif" width="85%"><br><sub><a href="media/feature_controls.mp4">full-quality video</a></sub></p>

### Sharper fonts
Every one of the game's 8 fonts (menus, HUD, subtitles) redrawn at a much higher resolution, same layout.
<p align="center"><img src="media/feature_fonts.jpg" width="85%"></p>

### More blood, on every hit
Blood amount, size and lifetime are adjustable (Normal/More/Lots/Extreme).
<p align="center"><img src="media/feature_blood.jpg" width="85%"></p>

### Screen blood, dirt and rain
Optional effects drawn on the screen itself: blood/dirt from a nearby hit or explosion, and rain drops in
St. Nazaire's weather levels.
<p align="center">
  <img src="media/feature_screenfx.jpg" width="42%">
  <img src="media/feature_rain.jpg" width="42%">
</p>

### "Super Accuracy" — zero weapon spread, no recoil climb
An optional, honest toggle for players who want a steadier aim.
<p align="center"><img src="media/feature_accuracy.gif" width="85%"><br><sub><a href="media/feature_accuracy.mp4">full-quality video</a></sub></p>

### Mod support — textures, sounds, weapon stats
Drop a PNG into `mods\textures`, a WAV into `mods\sounds`, or a text file into `mods\weapons` — no game
files are shipped, every player builds their own from their own copy.

### A full Arabic language pack, mirrored right-to-left menus
Including a fully Arabic, mirrored version of this project's own settings screen.
<p align="center"><img src="media/feature_arabic.jpg" width="85%"></p>

### A launcher (English + Arabic) with setup checks and presets
Checks your game files and system, performance presets, in-launcher key binding, save backup, update check.
<p align="center">
  <img src="media/feature_launcher_en.jpg" width="42%">
  <img src="media/feature_launcher_ar.jpg" width="42%">
</p>

### In-game "Recomp Settings" menu (F1) and F12 screenshots
Every setting above, changeable without leaving the game.
<p align="center"><img src="media/feature_recompsettings.gif" width="85%"><br><sub><a href="media/feature_recompsettings.mp4">full-quality video</a></sub></p>

## Please know (current limitations)

- Both the **USA** and the **European** versions of the game work.
- 60 to 165 fps run well on the author's PC (RTX 4060); 240 fps and weaker PCs may still stutter in busy scenes. If
  a mode stutters for you, pick a lower one and send `play_log.txt` (it holds frame-time lines).
- Sound may **rarely** cut out in very long sessions; a guard restarts it automatically, but if it doesn't,
  please attach `play_log.txt` to an issue.
- Weapon mods: only a weapon's magazine size is confirmed to work; damage, range and fire-rate keys are
  shipped but **experimental**. Enemy count (x2 to x5) is experimental and heavy: it can cost frames.
- Sound replacement mods are shipped but **untested end‑to‑end**.
- The **Map editor** is still experimental and off by default. The weapons of other missions were tested with the USA version only.
- Two players can play the campaign together on one PC. Campaign co-op is local only.
- The Arabic translation is partial; some mission subtitles stay in English or can clip in narrow boxes.
- Full list: [KNOWN_ISSUES.txt](KNOWN_ISSUES.txt).

## Install

You need Windows 10 or 11 (64-bit), a graphics card with Direct3D 11, and your own copy of the Xbox game.

1. Get the port from **[Releases](../../releases/latest)**, in one of two ways:
   - **Setup** (recommended, the smaller download): run it, choose a folder and press *Install*. Run it on an older copy to update it: your
     settings, saves, game files and own mods stay.
   - **ZIP:** unzip it anywhere you can write to (not `Program Files`).
2. Run **`Launcher.exe`** and press **INSTALL FROM ISO**, then choose the disc image of your own copy. You can also drop it on the window.
   It needs about 1.8 GB of free space, and you can delete the ISO afterwards.
   Already unpacked? Copy the files into the **`game`** folder yourself: `game\DEFAULT.XBE`, `game\DATA\...` and `game\EAGLRM.O`.
3. The *Play* tab shows green checks once everything is found. Pick your settings and press **PLAY**.
4. The first start (and every new area) builds shaders. Short stutters are normal and go away.

If Windows says that `vcruntime140.dll` is missing, install the
[Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe). You can also start `MOHEuropeanAssault.exe` directly:
it reads the same settings the launcher writes.

## Reporting a problem

Press **Report a problem** in the launcher: it makes `MoH_report.zip` with the logs, the settings and your system info (your Windows user
name is removed). Then open an [issue](../../issues/new) and attach it. By hand: `play_log.txt` and `play_log_prev.txt`, and after a crash
also `crash.txt` and `crash.dmp`.

- Say how long you had been playing, and whether you use overlays (RTSS, Discord, Steam).
- If parts of the ground turn pure black, press **F2** while it is black and attach the screenshot too.
- Windows SmartScreen or an antivirus may warn about the files because they are not signed. The release page has their SHA-256.

## Credits

- *Medal of Honor: European Assault* © Electronic Arts. The game itself is not included. The cover picture, the launcher music (a menu
  track of the game), the menu cursor, the fonts drawn from the game's own, and the weapon data for "all weapons" are or contain EA's
  property (see [LICENSE.txt](LICENSE.txt)).
- **[xboxrecomp](https://github.com/sp00nznet/xboxrecomp)** by sp00nz (MIT) — the static‑recompilation
  toolkit this whole project is built on.
- **[xemu](https://github.com/xemu-project/xemu)** (LGPL‑2.1+; espes, Jannik Vogel, Matt Borgerson and
  contributors) — the original‑Xbox audio/graphics chip emulation this port's sound and video code is
  derived from. Source of the derived files: see [SOURCE.txt](SOURCE.txt).
- **[xdvdfs](https://github.com/antangelo/xdvdfs)** by antangelo — a tool for unpacking Xbox disc images.
- **[vgmstream](https://github.com/vgmstream/vgmstream)** — used as a development/verification tool only.
- Written and debugged together with **[Claude Code](https://claude.com/claude-code)** (Anthropic), which
  wrote and reverse‑engineered most of this port's code interactively with the author.
- Microsoft DirectX 11, XAudio2, GDI+.

## License

The **source code** ([`source/`](source/)) is under the MIT licence ([source/LICENSE-PORT.txt](source/LICENSE-PORT.txt)); the
download package is free for personal, non-commercial use, shared unchanged and with all credits (see
[LICENSE.txt](LICENSE.txt)). The LGPL-covered parts are listed in [SOURCE.txt](SOURCE.txt). The recompiled game code is
not published.

---

# بالعربية

# ميدل أوف أونر: يوروبيان أسولت — نسخة الحاسوب

**الإصدار 0.9.4-beta** · ويندوز 10/11 (64 بت) · مشروع معجبين غير رسمي، بمساعدة [Claude Code](https://claude.com/claude-code)

نسخة أصلية لويندوز من لعبة *Medal of Honor: European Assault* (إكس بوكس)، صُنعت
بإعادة ترجمة برنامج اللعبة نفسه (`DEFAULT.XBE`) إلى تنفيذي يعمل على الحاسوب مباشرة — **هذه ليست محاكياً**،
كود اللعبة نفسه يعمل كـ x86-64 أصلي.

> المشروع غير مرتبط بشركة Electronic Arts ولا برعايتها. *Medal of Honor* و *European Assault* علامتان
> تجاريتان لشركة Electronic Arts. **اللعبة نفسها غير مرفقة — تحتاج نسختك الخاصة.**

**[⬇️ تحميل آخر إصدار](../../releases/latest)**

## الجديد في 0.9.4-beta

<!-- 0.9.4 ar -->

شكر خاص لصديقين لهذا المشروع:

- **jaygee241**: اكتشف الخطوط حول الأشياء الصغيرة المضيئة، وأبلغ عن اختفاء الأشياء الصغيرة والمباني البعيدة، وأُصلحت المشكلتان. واقترح
  أيضاً تحسين قطرات المطر على الشاشة والسلاح، ومنه جاءت فكرة انعكاسات السلاح الجديدة.
- **skulletan**: قدّم صور وأفكار مؤشرات الماوس الجديدة وعلامة الإصابة Airborne، وفكرة شريط التحمّل الدائري.

وشكراً لكل من فتح تذكرة أو أرسل تقرير كراش.

زر `F1` يفتح الإعدادات داخل اللعبة. وأغلب الإعدادات التالية موجودة في اللانشر أيضاً.

### العب الحملة مع صديقك على حاسوب واحد

<p align="center"><img src="media/m094_coop.gif" width="85%" alt="اللاعب الأول في الأعلى والثاني في الأسفل"><br><sub>اللاعب الأول في الأعلى والثاني في الأسفل. <a href="media/m094_coop.mp4">الفيديو بجودة كاملة</a></sub></p>

اللعبة الأصلية بلا حملة تعاونية. الآن يلعبها لاعبان بشاشة مقسومة.

- اللاعب الأول بالكيبورد والماوس في النصف الأعلى، والثاني بيد التحكم في النصف الأسفل.
- لكل لاعب واجهته ومصوّبه ومجال رؤيته.
- ترى جسم زميلك الكامل وحركاته وسلاحه، واسمه فوق رأسه (**Co-op names**).

من F1 > Controls > **Co-op campaign** ثم **Apply and restart**. مطفأة افتراضياً.

### تثبيت أسهل بكثير

- **Setup** (الأفضل، نحو 125 م.ب): اختر المجلد واضغط *تثبيت*. وإن شغّلته على نسخة قديمة يحدّثها، وتبقى إعداداتك وحفظك وملفات اللعبة وموداتك.
  ويمكنه إزالة النسخة أيضاً.
- **ZIP** (نحو 320 م.ب): فك الضغط والعب كالسابق. حجم Setup أصغر لأنه يحفظ الأصوات وصور الأشجار الجديدة بجودة عالية وليست مطابقة تماماً، أما الـ ZIP
  ففيه الملفات الأصلية.

- **التثبيت من ISO:** يأخذ اللانشر ملفات اللعبة مباشرة من صورة القرص الخاصة بنسختك. اضغط **تثبيت من ISO**، أو اسحب الملف إلى النافذة، أو ضعه بجانب
  `Launcher.exe`. تعمل الصور الكاملة وصور XISO المختصرة. يلزم نحو 1.8 GB من المساحة الفارغة. الملف يُقرأ فقط، ويمكنك حذفه بعدها. اللعبة نفسها غير مرفقة.
- يعمل مع [RecompLauncher](https://recomplauncher.com/game/moh-europeanassault-pc-port). وللعبة وللانشر أيقونة خاصة بكل منهما.

### أسرع وأكثر ثباتاً

- **إصلاح: الأرض السوداء والهبوط الحاد في الإطارات بعد عدة مهمات في جلسة واحدة.** ذاكرة المهمة المنتهية تُعاد الآن وتُستعمل من جديد. جُرّبت سبع مهمات
  متتالية بلا زيادة في الذاكرة ولا هبوط.
- إصلاح: كراش في المهمات المزدحمة مع تفعيل Keep corpses.
- المعالج وكرت الشاشة يعملان أقل بكثير للصورة نفسها، فتثبت الإطارات أكثر في المشاهد الثقيلة.
- تحميل أسرع. وخيار **Shader preload** (مفعّل افتراضياً) يجهّز الشيدرز أثناء الشعارات، فيقل التقطيع في الأماكن الجديدة.
- إصلاح: ظهور أجزاء من المرحلة فجأة عند الالتفات السريع، وارتعاش المباني والأسوار والأعمدة على بعد نحو 50 متراً.
- **Draw distance** يشمل الآن الأشياء الصغيرة والمباني البعيدة: الأعمدة والأسلاك والأسوار.

### شكل جديد

<p align="center"><img src="media/m094_winter.gif" width="85%" alt="كل درجات الثلج، تتغير مباشرة من قائمة F1"><br><sub>كل درجات الثلج، تتغير مباشرة من قائمة F1. <a href="media/m094_winter.mp4">الفيديو بجودة كاملة</a></sub></p>

- **مهمات الشتاء** (روسيا ومعركة الثغرة): ثلج يتساقط ورياح وبخار أنفاس وآثار أقدام غائرة في الثلج. لخيار **Snowfall** سبع درجات من الخفيف إلى العاصفة
  البيضاء، ودرجة متغيرة Dynamic.
- **الأشجار:** عددها أكثر بكثير في روسيا، وصورها جديدة وأوضح في روسيا والأردين.

<p align="center"><img src="media/m094_weapon_light.gif" width="85%" alt="اللمعة تتحرك عندما تلتف"><br><sub>اللمعة تتحرك عندما تلتف. <a href="media/m094_weapon_light.mp4">الفيديو بجودة كاملة</a></sub></p>

- **Weapon Lighting** جديد في مهمات الحملة الـ11. لمعة المصابيح والنار والطلقات والشمس تتحرك على المعدن عندما تلتف، والجدران تحجبها. Low وNormal وHigh
  تستعمل حتى 3 و9 و15 ضوءاً.

<p align="center"><img src="media/m094_rain.gif" width="85%" alt="قطرات المطر على الشاشة والسلاح"><br><sub>قطرات المطر على الشاشة والسلاح. <a href="media/m094_rain.mp4">الفيديو بجودة كاملة</a></sub></p>

- **قطرات مطر حقيقية** على الشاشة والسلاح: تكسر الصورة وتنزلق وتندمج وتترك أثراً.
- **Weapon blood** و**Weapon dust** و**Weapon rain** صارت ثلاثة إعدادات منفصلة.

- **Sky** (مطفأ افتراضياً): غيوم متحركة وشمس وقمر ونجوم. و**Sky planes**: مقاتلات وأسراب ونيران مضادة فوق المعركة.
- **Ambient occlusion** (مفعّل)، و**Contact shadows** و**Specular surfaces** و**Parallax** (مطفأة افتراضياً): زوايا أنعم، وظلال تحت الأشياء، ولمعة الشمس على
  الأسطح، وعمق حقيقي في الجدران والأرض.
- **Lens flare** و**Starburst** و**Light dazzle** و**Lens dirt**، كل واحد من 0 إلى 200%. و**Explosion light**: الانفجار يضيء ما حوله.

- **Motion blur**، وسبعة **فلاتر شاشة** (حبيبات فيلم، وشريط أخبار 1940، وغيرها)، وGamma وContrast وBrightness وSaturation.

<p align="center"><img src="media/m094_bloom_before.jpg" width="48%" alt="الخطوط حول الأشياء الصغيرة المضيئة: قبل (يسار)، بعد (يمين)"> <img src="media/m094_bloom_after.jpg" width="48%" alt="الخطوط حول الأشياء الصغيرة المضيئة: قبل (يسار)، بعد (يمين)"><br><sub>الخطوط حول الأشياء الصغيرة المضيئة: قبل (يسار)، بعد (يمين)</sub></p>

- إصلاح: خطوط عمودية حول الأشياء الصغيرة المضيئة في الظلام. كان سببها توهج اللعبة الأصلي، وهو الآن مطفأ.

### طرق جديدة للقتال

<p align="center"><img src="media/m094_airstrike.gif" width="85%" alt="الغارة الجوية"><br><sub>الغارة الجوية. <a href="media/m094_airstrike.mp4">الفيديو بجودة كاملة</a></sub></p>

- **الغارة الجوية (Air strike):** صوّب على مكان واضغط **V**. يُخرج هولت جهاز اللاسلكي ويتصل بالقيادة، ثم تقصف طائرة المكان. يمكنها تدمير الدبابات. نداء واحد،
  ويجهز من جديد بعد دقيقة ونصف.

<p align="center"><img src="media/m094_killcam.gif" width="85%" alt="كاميرا القتل"><br><sub>كاميرا القتل. <a href="media/m094_killcam.mp4">الفيديو بجودة كاملة</a></sub></p>

- **كاميرا القتل (Kill camera):** تطير الكاميرا بجانب العدو الذي أصبته بحركة بطيئة. Off / Long shots / Every kill (الافتراضي)، وتختار كم مرة تحدث.

<p align="center"><img src="media/m094_deadeye.gif" width="85%" alt="Dead Eye"><br><sub>Dead Eye. <a href="media/m094_deadeye.mp4">الفيديو بجودة كاملة</a></sub></p>

- **Dead Eye** (من Gameplay > **Adrenaline mode**، مطفأ افتراضياً): يبطؤ الوقت وتضع علامات على أهدافك، ثم يطلق جنديك عليها بالتتابع.

<p align="center"><img src="media/m094_thirdperson.gif" width="85%" alt="المنظور الثالث"><br><sub>المنظور الثالث. <a href="media/m094_thirdperson.mp4">الفيديو بجودة كاملة</a></sub></p>

- **المنظور الثالث (Third person)** (مطفأ افتراضياً): كاميرا من خلف الكتف، وجنديك يمسك السلاح الذي تحمله. زر **F7** يبدّله.
- **جسم اللاعب (Player body)** (مطفأ افتراضياً): انظر إلى الأسفل لترى صدرك ورجليك.
- **الحركة والتصويب:** انزلاق (انحنِ أثناء الركض)، والمشي داخل المنظار، وإعادة التعبئة أثناء التصويب، والميل التلقائي عند الزوايا (**Auto lean**)، وإسناد السلاح
  على ساتر (**Weapon mounting**). اركض وأنت منحنٍ أو منبطح فيقف الجندي ويركض.
- **القناصات:** المنظار يهتز مع التنفس. أمسك **Shift الأيسر** (أو اضغط العصا اليمنى) لحبس النفس.
- **حركة العلاج (Heal animation):** حقنة مورفين أو ضماد حسب صحتك.
- **نمط الإطلاق (Fire mode)** للأسلحة الرشاشة: Auto / Burst / Single، زر **B**.
<p align="center"><img src="media/m094_smoke.gif" width="85%" alt="القنبلة الدخانية"><br><sub>القنبلة الدخانية. <a href="media/m094_smoke.mp4">الفيديو بجودة كاملة</a></sub></p>

- **مطفأة افتراضياً، جرّبها:** القنابل الدخانية، والدرع، والتعبئة اليدوية، وارتداد أقوى، والوزن (ما تحمله يبطئك)، والنيران الصديقة، وتجدد الصحة، ورسائل القتال
  (ذخيرة قليلة، وإصابة، وصد الهجوم القريب بحركة بطيئة).

### كل الأسلحة في كل مهمات الحملة

بمحرر الخرائط تقدر تضع كل الأسلحة والقنابل (23) في أي مهمة من مهمات الحملة الـ11، بحركاتها وأصواتها.

جهّز المهمات أولاً من اللانشر: **متقدم > كل الأسلحة في كل المراحل**، كلها أو واحدة واحدة. تُصنع من ملفات نسختك في ثوانٍ وبلا إنترنت، وتأخذ نحو 30 م.ب
لكل مهمة. ملفاتك الأصلية لا تتغير.

> محرر الخرائط ما زال **تجريبياً** ومطفأ افتراضياً. تجهيز الأسلحة صُنع وجُرّب على النسخة الأمريكية. قد تختلف ملفات النسخة الأوروبية: عندها يخبرك اللانشر ولا
> يغيّر شيئاً.

### الدم وساحة المعركة

- **Blood style:** Game / 3D / Blood mist، مع الكمية والحجم والشكل.
- الدم يسيل على الجدران (**Blood flow**) ويتجمع تحت الجثث (**Blood pools**). والبقع أغمق وأقرب للواقع.
- **Dismemberment** (مطفأ افتراضياً)، ومعه **Gibs** للانفجارات القريبة.
<details><summary>عرض الفيديو (مشاهد دموية)</summary>

<p align="center"><img src="media/m094_dismember.gif" width="85%" alt="تقطيع الأوصال (Dismemberment)"><br><sub>تقطيع الأوصال (Dismemberment). <a href="media/m094_dismember.mp4">الفيديو بجودة كاملة</a></sub></p>

</details>

- **Keep corpses** أُصلح ولم يعد تجريبياً: الجثث تبقى عندما تبتعد، حتى **Unlimited**. مطفأ افتراضياً.
- إصلاح: اختفاء الدم من الجدران والأرض أثناء تحريك الكاميرا.

### الصوت

- **HRTF** (مطفأ افتراضياً): مع السماعات تميّز هل الصوت أمامك أم خلفك.
- **Echo** يتبع حجم المكان، و**Bullet whiz** يسمعك الرصاص الذي يمر قرب رأسك.
- **Holt voice:** هولت يصرخ بأوامره للفريق.
- إصلاح: جمل كلام كانت تضيع أثناء القتال.

### الواجهة والمصوّب والتحكم

- **Customize HUD:** حرّك كل جزء من الواجهة أو كبّره أو خفّفه أو أخفه. ومع **Auto** تظهر الواجهة كلها عند الحاجة فقط.
- **Crosshair system:** Original، أو Game (أشكال أخرى)، أو Free (شكلك وحجمك وألوانك، ويتبع فوهة السلاح).
- مؤشرات ماوس وعلامات إصابة جديدة، وشريط تحمّل دائري، وأشكال وألوان لعلامة الفريق، وتحذير فوق قنابل الأعداء.
- رسالة الالتقاط تعرض صورة السلاح الموجود على الأرض نفسه. و**Pickup glow** يستبدل الأيقونات الطائرة.
- إعداد **FOV (ADS)** منفصل للتصويب، وإعداد **Aim assist**.

### القوائم واللانشر

- **بحث** في كل الإعدادات في F1 وفي اللانشر (**Ctrl+F**)، بالعربية والإنجليزية.
- 72 إعداداً و4 أزرار إضافية في اللانشر، وأشرطة تحريك للإعدادات الكثيرة القيم.
- **Menu animations:** Original / Fast / Instant. و**Pause when unfocused** يوقف اللعبة وأنت في نافذة أخرى.

### توازن الأسلحة

- طلقات ‎.45 Auto وThompson وMP40 وPPSh وStG وBAR يقل ضررها مع المسافة: كامل حتى 20 متراً، وينزل إلى النصف عند 60 متراً وما بعدها.
- المخازن مثل الأسلحة الحقيقية: Thompson 30، وLee-Enfield 10، والشوزن 5، وMG42 250. ورشاشات MG42 المثبتة لها حزام محدود.
- الحقيبة الطبية تعالج نسبة عشوائية من 20 إلى 50%، وتعمل فوراً إذا التقطتها وأنت مصاب.

### لصانعي المودات

- خرائط مواد لأسطح العالم: height وnormal وroughness وmetallic وemissive وgloss. انظر `mods\README_PBR.txt`.
- الصور والأصوات المستخرجة مرتبة حسب المرحلة.
- مجلد `mods\textures` فارغ الآن ومخصص لصورك أنت، وصورك تغلب ملفات المشروع التي انتقلت إلى `mods\recomp`.

### إصلاحات أصغر

- سلاح StG44 كان أحياناً يعرض حركة الإطلاق بلا رصاصة.
- السلاح الذي التقطته كان قد يبقى مرسوماً تحتك.
- «إعادة التشغيل» من الإعدادات كانت تغلق اللعبة ولا تفتحها عند وجود نسختين مفتوحتين.
- الجنود الأصدقاء الذين تحذفهم المهمة لا يختفون أمامك.
- **Corpse fix (60 Hz physics)** لم يعد يجعل الدبابات سريعة جداً.

<!-- /0.9.4 ar -->

## الإصدارات الأقدم

<details>
<summary><b>الجديد في 0.9.3-beta: محرر الخرائط وآثار الدم والشاشة العريضة والكاميرا الحرة</b></summary>

أكبر إصدار حتى الآن: **محرر خرائط**، ونظام **إضاءة للسلاح**، وآثار دم، ودعم الشاشة العريضة جداً، وكاميرا حرة، وخيارات لعب كثيرة،
وأدوات للعثور على أسباب الكراش.

> ⚠️ **محرر الخرائط تجريبي.** مطفأ افتراضياً وما زال قيد الاختبار. ممكن تواجه أخطاء، وفي حالات نادرة قد يكرش اللعبة أو يجمّدها،
> خاصة مع عدد كبير من الجنود أو عند تبديل المراحل. تعديلاتك محفوظة لكل مرحلة في `mods\maps\`؛ إذا تعطلت مرحلة أطفئ المحرر أو
> احذف ملفها. أبلغ عن المشاكل في GitHub Issues مع `play_log.txt` و`crash.txt`.

### محرر الخرائط (تجريبي)

<p align="center"><img src="media/m093_mapeditor.gif" width="85%"><br><sub><a href="media/m093_mapeditor.mp4">الفيديو بجودة كاملة</a></sub></p>

فعّله من F1 > Mods and tools > Map editor، ثم اضغط **Insert** للكاميرا الحرة، ثم **Numpad 0** لنافذة المحرر.

- **الشخصيات:** اسحب أي نوع جندي ألماني أو حليف إلى العالم. يهبط حيث يشير الماوس، على الأرض أو فوق صندوق. شكل شفاف يتبع الماوس أثناء السحب.
- **الأغراض:** اسحب الأغراض التي تعرفها المرحلة (حقيبة طبية، ذخيرة، وثائق، أسلحة المرحلة). تتوهج ويمكن التقاطها.
- **المناطق (Zones):** مناطق ولادة من صنعك. اختر نوع الجندي، وعدد الجنود في الموجة، ونصف القطر، وعدد الموجات، ومسافة الاستيقاظ، ثم
  اسحب "New zone" إلى العالم. يولد الجنود داخل الحلقة ويتجولون فيها، وتأتي الموجة التالية بعد أن تبتعد ثم ترجع.
- **الحذف:** نقرة قصيرة بالزر الأيمن تحذف الجندي أو الغرض أو المنطقة تحت المؤشر (أبقِ الزر مضغوطاً للنظر حولك).
- الجنود الذين تضعهم يبقون في مكانهم ويقاتلون ويحتمون ويرمون القنابل. حتى 16 جندياً حياً من المحرر.
- كل شي يُحفظ لكل مهمة في `mods\maps\<level>.txt` ويعود عند بدء المهمة وبعد إعادتها. زر **Edits: On/Off** يبدأ المرحلة كما صنعتها
  اللعبة دون حذف ملفك.

*حدود معروفة:* 16 جندياً حياً كحد أقصى؛ لا تدوير للأغراض؛ لا أسلحة من مراحل أخرى؛ لا تحرير للمنطقة بعد وضعها؛ الحلقات تظهر عبر
الجدران؛ قد يولد جندي داخل صندوق؛ معاينة السحب شكل بديل لا الموديل الحقيقي؛ لا يمكن حذف أغراض المرحلة الأصلية؛ نص النافذة
بالإنجليزية فقط؛ ليس في المشغّل بعد.

### إضاءة السلاح

<p align="center"><img src="media/m093_weaponlight_on.jpg" width="49%"> <img src="media/m093_weaponlight_off.jpg" width="49%"><br><sub>يسار: مفعّلة (مطر ودم على السلاح واليدين). يمين: مطفأة.</sub></p>

F1 > Effects > **Weapon lighting**: Off / Low / Normal / High / Extreme. السلاح واليدان يأخذان ضوءاً واتجاهاً وانعكاسات من المشهد
(مصباح على يمينك يضيء الجهة اليمنى من السلاح)، مع غبار بعد الانفجارات وبقع دم عند إصابتك وقطرات مطر متحركة. بلا كلفة إطارات.

### آثار الدم

<p align="center"><img src="media/m093_blood_stains.gif" width="85%"><br><sub><a href="media/m093_blood_stains.mp4">الفيديو بجودة كاملة</a></sub></p>

الإصابات تترك دماً على الجدران والأرض، والموت يترك بركة. مرسومة من صور دم خاصة، بلون إعداد Blood colour، في كل المراحل.
F1 > Effects > **Blood stains** (Off / Low / Normal / High) و**Stain limit**.

### إحساس السلاح

<p align="center"><img src="media/m093_gunsway_off.gif" width="48%"> <img src="media/m093_gunsway_on.gif" width="48%"><br><sub>Gun sway: مطفأ (يسار)، مفعّل (يمين). القوة من 1 إلى 5.</sub></p>

للسلاح وزن: عند تدوير الكاميرا يتأخر ثم يلحق بتأرجح صغير.

<p align="center"><img src="media/m093_sprint_pose.gif" width="85%"><br><sub><a href="media/m093_sprint_pose.mp4">الفيديو بجودة كاملة</a></sub></p>

**وضعية الركض:** أثناء الركض يُحمل السلاح عبر الجسم ويتأرجح مع الخطوات. الإطلاق أو التصويب يعيده فوراً.

<p align="center"><img src="media/m093_scope_sway.gif" width="85%"><br><sub><a href="media/m093_scope_sway.mp4">الفيديو بجودة كاملة</a></sub></p>

**اهتزاز المنظار:** عندما تقل صحتك عن الربع، يتحرك التصويب في المنظار بموجة بطيئة.

### علامة الإصابة والانفجارات

<p align="center"><img src="media/m093_hit_marker.gif" width="85%"><br><sub>X بيضاء عند إصابة عدو، X حمراء عند قتله. <a href="media/m093_hit_marker.mp4">الفيديو بجودة كاملة</a></sub></p>

<p align="center"><img src="media/m093_explosion_normal.gif" width="48%"> <img src="media/m093_explosion_x4.gif" width="48%"><br><sub>حجم الانفجار: عادي (يسار)، x4 (يمين). الخيارات: Normal / x1.5 / x2 / x3 / x4. الضرر ونصف القطر لا يتغيران.</sub></p>

### الكاميرا الحرة

<p align="center"><img src="media/m093_freecam.jpg" width="85%"></p>

اضغط **Insert** في المهمة لتترك الجندي وتطير أينما شئت (W A S D والماوس، Space / C للأعلى والأسفل، Shift أسرع، Ctrl أبطأ).
العالم يقف افتراضياً، أو يستمر إن اخترت.

### أشياء جديدة أخرى

- **قنابل الأعداء:** الأعداء الذين يطلقون عليك يرمون قنابل (Gameplay > Enemy grenades: منخفض / متوسط / عالٍ). اللعبة الأصلية
  لا ترمي الأعداء قنابل في المراحل التي جرّبناها.
- **الشاشة العريضة جداً:** F1 > Video > **Aspect ratio** (4:3 / 16:9 / 21:9 / Auto، يحتاج إعادة تشغيل). يتسع المنظر للجانبين، وتذهب
  عناصر الـ HUD إلى حواف الشاشة، وتبقى القوائم 16:9.
- **نمط الضرر** (عادي / ضرر منخفض): المسدسات والرشاشات تحتاج 7 إصابات للقتل، والبنادق الثقيلة طلقة رأس أو طلقتي جسم.
- **تبويب الغش (Cheats)** في المشغّل وF1: ذخيرة لا نهائية، لا تُقتل، انتحار، فتح كل المراحل (ملف الحفظ لا يتغير)، الدقة الفائقة،
  رفاق الفريق (عادي / قوي / ضعيف).
- **تبديل السلاح تلقائياً:** مطفأ / عند فراغ المخزن / عند نفاد الذخيرة.
- **ماكرو القنبلة:** أمسك زر القنبلة لإخراجها وسحب الدبوس، وأفلته للرمي؛ يعود سلاحك بعدها.
- **عجلة الماوس = تبديل السلاح** (في المنظار تبقى للتقريب).
- **أصوات الألم والتنفس** بملفات WAV خاصة بك في `mods\sounds\`، بلا كلفة إطارات.
- **الـ HUD:** شريط ستامينا عمودي، أيقونة RUN رابعة، أيقونات وضعيات أوضح، 5 أنماط لأيقونات اليد (Xbox، Xbox 360، PS2/PS3، PS4،
  PS5)، وأكثر من 17 عنصراً من الـ HUD تخفيه واحداً واحداً.
- **الصوت Stereo:** Original أو Mono. *إذا بدا أن صوتاً يخفت أو يختفي عند تدوير الكاميرا لجهة، حوّله إلى Mono.*
- **إصلاح تصويب البنادق الثقيلة** (Gewehr وM1 Garand والمناظير وغيرها) عند الإطارات العالية.
- **تعديل الخامات:** صارت ملفات DDS من نوع BC7 وBC4 وBC5 تعمل.
- **قائمة F1** مقسمة إلى فئات، تتحرك وتتغير مقاساتها، وعجلة الماوس تمرّرها.
- **الماوس في القوائم:** شاشات خرائط الحملات والمهام تتبع المؤشر؛ والعجلة تقرّب أول منظار في المرحلة.
- **إصلاحات:** تقطيع عند دخول مرحلة مع حزم خامات كبيرة جداً؛ كراش عند دخول مرحلة جديدة؛ طيران الجثث في الهواء عند الإطارات العالية
  (خيار **Corpse fix (60 Hz physics)**، مطفأ افتراضياً وقد يجمّد اللعبة).

</details>

<details>
<summary><b>الجديد في 0.9.2-beta: الكار بالمنظار وسرعة الرمي الآلي</b></summary>

إصدار إصلاحات صغير لثلاث مشاكل أبلغ عنها اللاعبون:

- **بندقية Karabiner 98k تصيب الآن بالمنظار أيضاً.** أصلحت 0.9.1 الرمي من الوسط، وبقيت الرصاصة مع المنظار تخرج بعيداً عن
  المؤشر عند الإطارات العالية. صارت الطلقات بالمنظار تتبع الكاميرا بدقة كالرمي العادي.
- **عجلة الماوس تقرّب وتبعّد منظار القناص.** أثناء المنظار تقرّب العجلة للأعلى وتبعّد للأسفل عبر خطوات التقريب الأصلية
  في اللعبة، مثل أسهم لوحة المفاتيح وأزرار اليد (وهي ما زالت تعمل).
- **سرعة الرمي الآلي** (صف جديد في Recomp Settings وفي المشغّل): من 60 إطاراً فما فوق كان MP40 وغيره من الأسلحة الآلية
  يطلق أسرع بنحو 1.6 مرة مما لُعبت عليه اللعبة عند 30 إطاراً. اختر **Fast** (سرعة اللعبة نفسها)، أو **Normal** (إيقاع 30
  إطاراً، وهو الافتراضي الجديد)، أو **Slow** أو **Slowest**. يؤثر على الأسلحة الآلية فقط، لا الكار ولا المسدسات. ملاحظة:
  اللعبة تطلق رصاصها مزدوجاً، فالسرعة تُحسب لكل زوج.

</details>

<details>
<summary><b>الجديد في 0.9.1-beta: أسرع، وخيارات أكثر، وضبط الذكاء الاصطناعي، ومفتوح المصدر</b></summary>

### أسرع — بالقياس، على الجهاز نفسه وبالإعدادات نفسها

اختبار مقارنة بين تنفيذي 0.9.0-beta وهذا التنفيذي (RTX 4060، سقف 165 هرتز، المرحلة نفسها والمسار نفسه):

| | 0.9.0-beta | 0.9.1-beta | التغيّر |
|---|---|---|---|
| وسيط الإطارات | 131 | **161** | +23% |
| أبطأ 10% من الوقت | 89 | **145** | **+63%** |
| وسيط أدنى 1% | 94 | **107** | +14% |

في أثقل الأماكن في اختبار المطوّر (حيث كانت 0.9.0 تهبط إلى 80–125 إطاراً) تبقى النسخة الجديدة فوق 150. يختلف
المكسب من جهاز لآخر، والمشاهد الأثقل تكسب أكثر. ما تغيّر في الداخل:

- كود اللعبة كله مبني بـ **التحسين الموجَّه بالتجربة (PGO)** مدرَّباً على لعب حقيقي.
- عناوين **سجلات المعالج وذاكرة اللعبة** تُحمَّل مرة لكل دالة بدل قبل كل وصول تقريباً، في كل الدوال المترجمة (21,741).
- **أولوية لخيط اللعبة** في قفل المعالج المُحاكى: لم يعد خيط آخر يحتفظ به أجزاء من الثانية (الانتظار نزل من 5–6
  مللي ثانية إلى أقل من 1 في الإطار).
- قراءات متغيرات البيئة تُجاب من ذاكرة مؤقتة لكل خيط (كانت تُستدعى في كل إطار).
- **مراقب تقطّع** وسطر `[FRAMES]` كل ثانية في `play_log.txt` (أزمنة الإطارات وانتظار القفل) لتتبّع أي تقطيع من بلاغ.
- أدوات تشخيص المطوّر (فحوص الذكاء الاصطناعي وسجلات الطلقات وقياس التصويب) **محذوفة من نسخة اللاعب** عند البناء،
  فلا تكلّف أي إطار.

### إصلاحات اللعب

- **بندقية Karabiner 98k (وفئة البنادق السريعة كلها) تصيب الآن ما تضع عليه المؤشر عند 60 إطاراً فما فوق.** كانت اللعبة
  تُسقط عامل ارتداد الكاميرا من اتجاه الرصاصة عند معدلات الإطارات العالية، فتخرج الرصاصة أعلى بنحو 2° وتعبر فوق
  الأعداء على المدى، بينما كانت سليمة عند 30 إطاراً. أصبح الاتجاه نفسه عند كل معدل. يسري على رصاص اللاعب ذي سرعة
  الفوهة العالية (الكار والبنادق التي تشاركه الفئة)، لا الرشاشات ولا المسدسات. `RECOMP_AIM_FIX=0` يوقفه.
- **تعديلات الأسلحة:** الماسح لم يعد يقرأ `mods\weapons\README.txt` كأنه ملف سلاح.
- **مؤقّت القنبلة** (جديد، مفعّل افتراضياً ويمكن إيقافه): دائرة صغيرة بجانب الشاشة تعدّ الثواني من لحظة سحب
  الصاعق أو الرمي.

### خيارات جديدة (في اللانشر وفي إعدادات Recomp داخل اللعبة، بالعربية والإنجليزية)

- **عدد الأعداء (ثقيل، تجريبي)** — من x2 إلى x5 أضعاف الأعداء الذين تنتجهم نقاط الظهور (التعزيزات والعودة بعد
  الموت). يسري عند تحميل المهمة التالية، وقد يكلّف إطارات، ويمكن تشغيله أو إيقافه **لكل مستوى صعوبة** (مبتدئ،
  محترف، نخبة، بطل) بأربعة مفاتيح إضافية.
- **شريط التحمّل** — شريط أصفر للركض فوق مؤشر الأدرينالين، ينقص أثناء الركض؛ إذا فرغ تعود لسرعة المشي ويمتلئ بعد
  ثوانٍ. سرعة الركض ومدته ووقت التعافي خيارات.
- **لون الدم** — الأصلي / قرمزي (الافتراضي الجديد) / أحمر داكن / **مخصص** بصفوف الدرجة والتشبّع والسطوع ومربع لون.
  بقع الدم على الشاشة تحتفظ بلونها.
- **جودة النماذج** (مستوى التفاصيل لكل النماذج حسب المسافة): اللعبة (الأصلي) / أعلى / الأعلى. «أعلى» و«الأعلى»
  يرسمان النماذج الأفضل أبعد، فقد تكلّفان إطارات.
- **الخامات المستبدلة** — تشغيل/إيقاف **أثناء اللعب** لمقارنة صور اللعبة بصورك فوراً. اضغط **F9** للتبديل دون فتح القائمة.
- **تفريغ الخامات** صار: إيقاف / PNG / **DDS**. تُقرأ بدائل DDS بقارئ المشروع نفسه (24/32 بت غير مضغوط وDXT1/3/5،
  برأس قديم أو DX10).
- **مفتاح المطر الرئيسي** — *المطر* (الافتراضي **مطفأ**)؛ ما دام مطفأً تبقى صفوف المطر الأربعة الأخرى ظاهرة لكن
  معطّلة. عند تشغيله القوة الافتراضية «عادي». الضباب كما هو في اللعبة.
- **مطر الشاشة** صار مطفأً افتراضياً في الإعدادات المشحونة.
- **أذرع اللعب المنفصلة (تجريبي، لعب محلي لأكثر من لاعب)** — عند تشغيله تتحكم لوحة المفاتيح والفأرة باللاعب الأول وحده،
  وكل ذراع تتحكم باللاعب التالي (المنافذ 2 إلى 4)، فتعمل قائمة اللعب الجماعي الأصلية على جهاز واحد. لم يُتحقق بعد أن كل
  الأوضاع تعرض شاشة مقسومة. مطفأ افتراضياً ويسري
  بعد إعادة التشغيل.
- **إبقاء الجثث (تجريبي، مطفأ)** — تبقى الجثث على الأرض. قد يتجمد الجنود أو يظهرون مضاعفين عند تشغيله.

### القائمة داخل اللعبة والملفات

- **F1 يفتح إعدادات Recomp أثناء اللعب** واللعبة تستمر خلفها. اللوحة نافذة (62% × 78% من نافذة اللعبة) بدل
  استيلاء كامل على الشاشة؛ وF1 أو زر Y بالذراع يعيد فتحها فوراً بعد الإغلاق. قائمة الإيقاف لم تُمسّ. أثناء ظهور
  اللوحة لا تصل أوامر للعبة، وتُحرَّر المفاتيح المضغوطة عند إغلاقها.
- **ملفات الحفظ وصور أقسام الإكس بوكس صارت في `xboxdata\`** بجانب اللعبة بدل 4–5 غيغابايت من الملفات المتناثرة تحت
  `%LOCALAPPDATA%\xboxrecomp`. تُنسخ الحفظات القديمة مرة واحدة (المجلد القديم يبقى كما هو).
- **لغة قائمة Recomp** تتبع لغة اللعبة (إنجليزي / عربي).

### الذكاء الاصطناعي والصعوبة (ملفات نصية، بلا ملفات من اللعبة)

- **`mods\ai\tuning.txt`**: **صحة اللاعب القصوى** و**الإسعافات** و**ضرر الأعداء** لكل مستوى صعوبة
  (`MaxHealth.Recruit/Veteran/Elite/Hero` و`Revives.*` و`EnemyDamage`) إضافة إلى `EnemyCount`. انظر `mods\ai\README.txt`.
- **`mods\ai\defs.txt`**: استبدال أو تضخيم أي حقل عددي مسمّى في تعريفات اللعبة بالاسم (CRC32 للاسم) أو بالتجزئة،
  ويمكن حصره في موضع نداء واحد.
- ملاحظات البحث في ملف README ذلك المجلد: في هذه اللعبة الصعوبة تغيّر **اللاعب فقط** (الصحة 400/200/100/50 والإسعافات
  2/1/0/0)؛ دقة الأعداء وزمن ردّهم ومدى نظرهم **غير معروضة** هناك.

### مفتوح المصدر

- **كود المشروع منشور** في [`source/`](source/) برخصة MIT: كود المنفذ والمشغّل وشاشة الإعدادات داخل اللعبة وأدوات
  البحث داخل اللعبة وحزمة xboxrecomp بتعديلات المشروع. كود اللعبة المُعاد ترجمته نفسه (كود EA المترجَم آلياً) غير
  مضمَّن؛ ويسرد `gen_hand_edits.txt` كل تعديل يدوي أُجري فيه. انظر [source/README.md](source/README.md).

### أخرى

- يعرض المشغّل الإصدار 0.9.2-beta ويقارن نفسه بأحدث إصدار على GitHub.
- القيم الافتراضية في `recomp_settings.ini` المشحون: المطر مطفأ، والباقي كما كان.

</details>

## أفكار لإصدارات قادمة (بلا وعود)

لا تاريخ لأي منها، وبعضها قد يتبين أنه مستحيل:

- أشياء أكثر في محرر الخرائط (صناديق وبراميل ومركبات ورشاشات مثبتة)، وتدويرها، وتعديل المنطقة بعد وضعها.
- نافذة محرر الخرائط بالعربية.
- جنود يستعملون سواتر اللعبة فعلاً.
- موديلات شخصيات أعلى تفصيلاً.
- تغيير كل الإعدادات أثناء اللعب دون إعادة تشغيل.
- برك دم تسيل عند حافة السطح.

[دليل اللعب عبر الشبكة المحلية أو الإنترنت](source/mygame/NETPLAY.md)

## الميزات

اقرأ **[قصة تطوير المشروع كاملة](PROJECT_STORY.md)** (بالإنجليزية حالياً) لمعرفة كيف بُنيت كل ميزة.

### رسم Direct3D 11 — شاشة عريضة، 4K، مجال رؤية ومسافة رسم أكبر
<p align="center"><img src="media/feature_renderer.jpg" width="85%"></p>

### ماوس وكيبورد بتصويب أصلي، أيقونات أزرار تتبدل تلقائياً
<p align="center"><img src="media/feature_controls.gif" width="85%"><br><sub><a href="media/feature_controls.mp4">full-quality video</a></sub></p>

### خطوط أوضح لكل النصوص
<p align="center"><img src="media/feature_fonts.jpg" width="85%"></p>

### دم أكثر، على كل إصابة
<p align="center"><img src="media/feature_blood.jpg" width="85%"></p>

### دم وغبار ومطر على الشاشة نفسها
<p align="center">
  <img src="media/feature_screenfx.jpg" width="42%">
  <img src="media/feature_rain.jpg" width="42%">
</p>

### دقة عالية بلا ارتداد أو تشتت رصاص "Super Accuracy"
<p align="center"><img src="media/feature_accuracy.gif" width="85%"><br><sub><a href="media/feature_accuracy.mp4">full-quality video</a></sub></p>

### دعم التعديلات — خامات، أصوات، إحصائيات الأسلحة
استبدال أي خامة من `mods\textures`، أو صوت من `mods\sounds`، أو تعديل إحصائيات سلاح بملف نصي في
`mods\weapons` — لا تُشحن أي ملفات من اللعبة، كل لاعب يصنع ملفاته من نسخته الخاصة.

### حزمة لغة عربية كاملة تجريبياً بقوائم من اليمين لليسار
<p align="center"><img src="media/feature_arabic.jpg" width="85%"></p>

### مشغّل (لانشر) عربي/إنجليزي بفحص الملفات وإعدادات جاهزة
<p align="center">
  <img src="media/feature_launcher_en.jpg" width="42%">
  <img src="media/feature_launcher_ar.jpg" width="42%">
</p>

### قائمة "Recomp Settings" داخل اللعبة (F1) ولقطة شاشة بـ F12
<p align="center"><img src="media/feature_recompsettings.gif" width="85%"><br><sub><a href="media/feature_recompsettings.mp4">full-quality video</a></sub></p>

## معلومات مهمة

- النسختان الأمريكية والأوروبية تعملان.
- من 60 حتى 165 إطاراً تعمل جيداً على جهاز المطوّر (RTX 4060). قد تتقطع 240 إطاراً والأجهزة الأضعف في المشاهد المزدحمة.
- قد يختفي الصوت نادراً في الجلسات الطويلة، ويعود تلقائياً في الغالب.
- محرر الخرائط ما زال تجريبياً ومطفأ افتراضياً. وأسلحة المراحل الأخرى جُرّبت على النسخة الأمريكية فقط.
- تعديلات الأسلحة والأصوات تجريبية جزئياً، والترجمة العربية جزئية.
- القائمة الكاملة: [KNOWN_ISSUES.txt](KNOWN_ISSUES.txt).

## التثبيت

تحتاج ويندوز 10 أو 11 (64 بت)، وكرت شاشة يدعم Direct3D 11، ونسختك الخاصة من لعبة الإكس بوكس.

1. نزّل النسخة من [الإصدارات](../../releases/latest) بإحدى طريقتين:
   - **Setup** (الأفضل، والتحميل أصغر): شغّله واختر المجلد واضغط *تثبيت*. وإن شغّلته على نسخة قديمة يحدّثها، وتبقى إعداداتك وحفظك وملفات
     اللعبة وموداتك.
   - **ZIP:** فك الضغط في أي مجلد تقدر الكتابة فيه (ليس `Program Files`).
2. شغّل **`Launcher.exe`** (زر العربية أسفل اليسار) واضغط **تثبيت من ISO** واختر صورة القرص من نسختك، أو اسحبها إلى النافذة. يلزم نحو 1.8 GB
   من المساحة الفارغة، ويمكنك حذف الـ ISO بعدها.
   ملفاتك مستخرجة مسبقاً؟ انسخها بنفسك إلى مجلد **`game`**: `game\DEFAULT.XBE` و`game\DATA` و`game\EAGLRM.O`.
3. تظهر علامات خضراء في صفحة اللعب عندما تكتمل الملفات. اضبط إعداداتك واضغط **العب**.
4. أول تشغيل، وكل مكان جديد، يبني الشيدرز. التقطيع القصير طبيعي ويزول.

إن ظهرت رسالة نقص `vcruntime140.dll` ثبّت [Visual C++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe).

## الإبلاغ عن مشكلة

اضغط **Report a problem** في اللانشر، فيصنع لك `MoH_report.zip` وفيه اللوغات والإعدادات ومعلومات النظام (مع حذف اسم مستخدم ويندوز). ثم افتح
[تذكرة](../../issues/new) وأرفقه. واذكر كم لعبت من الوقت وهل تستعمل برامج تراكب (RTSS وDiscord وSteam).

- إذا صارت أجزاء من الأرض سوداء تماماً، اضغط **F2** وهي سوداء وأرفق اللقطة أيضاً.
- قد يعرض ويندوز تحذير SmartScreen لأن الملفات غير موقّعة، وهذا متوقع.

## الشكر والترخيص

انظر الأقسام الإنجليزية أعلاه (Credits / License) — نفس الشكر والترخيص يسريان على النسخة العربية من هذا
المشروع.
