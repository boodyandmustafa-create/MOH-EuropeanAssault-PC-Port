## Experimental LAN mode - protocol 19

### Connect from the game menu

Use matching builds and USA data in separate folders. Graphics settings are local. For a same-PC test run Open-Menus.cmd and use Alt+Tab to switch windows.

1. Select your profile, then **Online > LAN > Host > Host Game**. The game starts lan_server.exe in the background for this session. Keep it beside MOHEuropeanAssault.exe. No internet connection, directory service or router port forwarding is needed on a trusted LAN.
2. Choose **Online > LAN > Join** on each other PC. Discovery shows the computer name, occupancy and ping. Use Left or Right to select a host and confirm **Join Game**. If broadcast is unavailable, type the host IPv4 address. Use 127.0.0.1 on the same PC. Set MOHEA_NAME before launch to override the computer name.
3. With two or three people connected, select **Host Game** again to start setup. At four players setup starts automatically. The roster locks when setup begins. The host selects mode, rules and map after connection. Each joining player waits during setup. Each player chooses their character privately and confirms with R or A. Back cancels readiness. The host confirms again to start the countdown.
4. During play, Escape or Start opens local settings while the match continues. Tab or controller Back (Select) toggles the match scoreboard. Press F7 to toggle a rematch vote. The host can press F8 for a rematch or F9 to return all players to game setup to select the next map. F10 disconnects. During a LAN or dedicated round, a disconnected guest can choose **Reconnect** or **Return to main menu**. Use F11 or Alt+Enter for fullscreen. Set MOHEA_WINDOWED=1 to start windowed.
5. Single Player and Splitscreen remain offline options.

Join remembers the last valid IPv4 address you typed in online.ini, separately for LAN and Dedicated. Type a new address to replace it, or use Left or Right to browse discovered games. Favorites stay separate.

On Final Statistics the host selects Continue or Play Again. The menu keeps running locally while waiting for the other players. A short press is queued until everyone reaches the results screen. Loading the next map still depends on each machine.

LAN menu games use UDP 27963 for discovery and ENet gameplay and TCP 27962 for fallback and reconnects. Allow the game and server on your private network. The LAN browser does not query the optional public directory. On networks that block broadcasts, type the host's LAN IPv4 address. The older two-player command-line mode uses separate ports (TCP/UDP 27960).

### Online controls

Use **Settings** on a Host or Join page. Choose Next Field, Save or Cancel with the menu controls. Tab cycles fields, Enter saves and Esc cancels. Type letters, digits, spaces, hyphens or underscores. The first character replaces the field. Backspace removes one character. Player and LAN server names persist in online.ini. Dedicated name and capacity persist in lan_server.ini. Menu password changes last for this connection only. A separately configured server password in lan_server.ini remains in effect on subsequent launches.

| Screen | Controls |
| --- | --- |
| Browser | Left and Right scroll, F5 refreshes, F6 saves the current IPv4 address and F7 recalls it. LAN and Dedicated each have one saved address. |
| Character selection | F4 before moving replays the last saved directional selection for this player count. Check the selection before confirming. Different modes or initial selections can give a different character. |
| Match | Press Tab or controller Back (Select) to open or close the scoreboard. It shows kills, deaths, score and timing. A and B mark teams when available. Dedicated timing includes the wait for other players. |
| Results | Tab shows final statistics. F5 and F6 cycle map votes with previews from the local loading archives and F7 toggles a rematch vote. The host makes the final choice in the game's map menu. |

Use matching protocol 19 builds on all machines. The browser discovers local hosts and accepts direct IPv4 addresses. For optional directory discovery, open Dedicated > Join > Settings and enter a DNS hostname in Directory DNS. The browser queries up to 16 IPv4 addresses returned by that name on the dedicated discovery port. The administrator maintains the DNS records. No public list, port forwarding or NAT traversal is provided. Mode and map are chosen after the party fills.

### Independent simulation on Windows

Place Start-Simulation.cmd, Start-Simulation.ps1, simulation.ini and lan_server.exe together. Place a complete game installation with a separate, initialized USA profile in the simulation subfolder. Set Players to 2, 3 or 4 in simulation.ini and keep Simulation=1. Run Start-Simulation.cmd, then join from each player PC using Dedicated > Join. Type stop in the server console to exit.

This launcher runs a hidden, muted game process on the server PC. It needs a GPU and connects locally on TCP 27964. It supplies actor positions, health, matching ammunition, grenade corrections and scores without occupying a player slot. The first player still operates the game setup. Pickups, explosion effects, destructibles and objectives can diverge. The server has no hit rewind or automatic playlist management.

### Two to four players through a server

For in-game hosting, put lan_server.exe and lan_server.ini beside the game. Choose **Online > Dedicated > Host > Start Server**. The game starts a background server for one session and connects locally with the configured password. The lobby defaults to four slots. With two or three players connected, wait for friends or select **Start Server** again to begin setup. A full lobby starts automatically. Back cancels the wait. Settings lets you set the server name, password and maximum players. The in-game limit uses MenuCapacity in lan_server.ini. Existing standalone Players=2 settings no longer force a two-person menu lobby.

For a persistent server running separately, follow these steps.

1. Put lan_server.exe, Start-Server.cmd and lan_server.ini together. Set Players to 2, 3 or 4, choose Name and optionally Password, then run Start-Server.cmd. The console accepts status, `kick 1` through `kick 4` and `stop`. Restart to apply configuration changes.
2. On each PC choose **Online > Dedicated > Join** and select the server. Use Left and Right to browse or type the server IPv4 address. Automatic discovery is limited to the local network. The host picks the map and mode after the seats fill. A star indicates password protection. Alternatively launch Join-Server.cmd with its IPv4 address. The server shares UDP 27963 between discovery and reliable ENet gameplay. Clients try ENet first, then TCP 27962 if the UDP handshake times out. Seat recovery uses TCP 27962. Set MOHEA_TCP_ONLY=1 on a client to force TCP. Keep both ports available. Allow the relevant ports on the trusted private network only.
3. Fill every configured seat. The first connected player sets up the match. Each PC uses its own profile, character selector and camera. The server sends a shared time step and collects inputs each tick, so the slowest PC limits the group. The elected player supplies actor corrections. This is the default relay mode.
4. If a guest disconnects during play, the host can keep playing even when alone. The guest's seat receives neutral input. After a brief network interruption the game tries to reconnect automatically. If that fails, or the guest chooses **Leave server**, select **Reconnect** in the disconnected menu to reclaim the same seat. Keep the game open. The ticket is held in memory and only works for that match. **Return to main menu** gives up the local retry option. A fresh process cannot join mid-round. If the leader drops and at least two players remain, the next connected player takes over. A party with missing players ends when it leaves gameplay.

MOHEA_PASSWORD supplies a default password for menu clients and direct menu hosts. Set MOHEA_SERVER_NAME to name a direct host. The legacy netplay.cmd host path has no password protection. Use a trusted LAN. Session traffic is unencrypted. All participants need matching protocol 19 binaries and menus.


### Network behavior and command line

Menus exchange one input per tick. Gameplay uses independent simulation rates and nonblocking snapshots. The host supplies controller 1, the joining instance controller 2. In legacy direct mode the client predicts local movement and smooths small host corrections. Large position differences snap to the host.
1. Use identical builds, game data and starting profiles. Keep separate working folders for two instances on one PC. Each needs MOHEuropeanAssault.exe, netplay.cmd and game\default.xbe with the rest of the extracted disc.
2. Run `netplay.cmd host` first. Within 90 seconds run `netplay.cmd 127.0.0.1` from the other folder, or substitute the host's IPv4 address on another PC.
3. Use keyboard and mouse on each PC. For a same-PC check, switch focus between windows. Choose the profile on the host. Confirm your character after automatic player registration. Esc is Start and 3 is Back.
4. Check play_log.txt for [NET] messages. A closed connection, invalid packet or sustained player count mismatch ends the session. The gameplay receive timeout is 12 seconds and blocking menu I/O uses 30 seconds.

Once both players are active, the joining instance applies host position, aim, matching-weapon ammunition and living-player health corrections each frame. The protocol orders players using the local controller table. It cannot detect every difference in world state, AI, timers, inventory or random numbers. The client attempts to match up to four live grenades by definition, position and remaining fuse time. Missing projectiles and explosions are not recreated. There is no rollback. The client filters damage through the latest host health and forwards a transition to zero to the game health setter. The elected host supplies round kill, death and score counters from the USA multiplayer statistics block. A single kill and death in the same update produce a named notification. Multiple simultaneous events can be ambiguous. Respawns, item availability, explosions, destructibles and objectives can still diverge. Direct clients keep a short position history to compare host corrections to acknowledged input. Large discontinuities still snap. No hit rewind is performed. Mouse movement uses the controller aim path. Launch without MOHEA_NET for ordinary offline play.

For the prepared same-PC folders, run Play-Two.cmd from the directory containing host and join. In the host window press Esc and choose the existing profile with the arrow keys and R. The host chooses the mode and map. Switch windows to ready each player with R, then confirm again on the host.

### Network tests

From the repository root run `python source/mygame/tests/test_netplay.py` with MinGW GCC on PATH. This builds the production networking code with scripted input, launches two native processes on loopback, checks both slots for 1,200 ticks and repeats with a deliberate player count mismatch. The test requires no game files. It covers delayed turns and packet gaps, four-seat score replication, two forced reconnects, map votes, server handoff and menu-host startup and cancellation. It also tests ready cancellation, host confirmation, matching ammunition, simulated grenade corrections, one death notification per health transition, unequal update rates, a return to menu traffic, disconnect, mixed ENet/TCP clients and UDP discovery.

### One-click launcher updates

Use the same Steam shortcut for `Launcher.exe` after each update. Leave Check for updates enabled. When a newer release appears on the Play tab, close the game and server and select **Install update**. The launcher displays download progress, closes after verification and reopens in the same directory. The updater uses the Windows runtime in the existing Proton prefix. No PowerShell or separately installed Python is needed on the player device.

The worker downloads the full player ZIP from the Online fork, checks the size and GitHub SHA-256 digest, and stages program files on the installation volume. It keeps extracted game data, saves, mods and personal settings. It attempts rollback on a file replacement error. Allow space for the ZIP, unpacked program and backup. Avoid powering off during installation.

For Windows release builds, install PyInstaller and certifi on the build machine. Run `python -m PyInstaller --onefile --windowed --name Updater source/mygame/tools/online_update.py`. Include `dist/Updater.exe` as `launcher/Updater.exe` alongside the setup folder in every full package. Use tag `vVERSION`, asset `MOH-EuropeanAssault-PC-Port-Online-VERSION.zip`, the same top-level folder name without .zip, and `VERSION` in launcher/version.txt. Test with `python source/mygame/tests/test_online_update.py` and g++ on PATH.

### Local build

For an existing USA checkout generated before the online shot and viewport hooks, run `python source/mygame/tools/lan_view.py` once before rebuilding. Fresh generation includes this step. During online play the renderer skips remote viewport setup, scene drawing and weapon passes. All players still run game logic and camera updates. Offline splitscreen retains all views.

Returning to the main menu keeps the local viewport assigned while the game unloads. Scene rendering stops on the first disconnected frame. Both display paths hold the last frame until the main menu returns. Slow loads may take several seconds. The title includes Online even for direct connections.

The Windows release launcher runs `launcher/setup/OnlineSetup.exe` on first use and when the generated menus need an update. Build the helper with `python -m PyInstaller --onedir --windowed --name OnlineSetup source/mygame/tools/setup_online.py` and copy the contents of `dist/OnlineSetup` into `launcher/setup`. To refresh an existing extracted installation manually, run the helper with the game installation as the working directory.

The supplied test folders use the USA image. On a fresh checkout run the following commands from the repository root with Python, Capstone, Visual Studio 2022 C++ and CMake installed. The generation helper consolidates the translation steps and four extra indirect calls used during development. It has not been verified end to end on a clean checkout.

```powershell
python source/mygame/tools/generate_netplay.py C:\path\to\DEFAULT.XBE
python source/mygame/tools/lan_menu.py C:\path\to\DATA\SHARED\UI\FE\mohfe.viv lan_menu.viv
python source/mygame/tools/lan_hd.py C:\path\to\DATA lan_hd
cmake -S source/mygame -B source/mygame/build -G "Visual Studio 17 2022" -A x64 -DRECOMP_REGS_CACHE=OFF
cmake --build source/mygame/build --config Release --target your_game_recomp lan_server
```

Copy build\Release\your_game_recomp.exe as MOHEuropeanAssault.exe into both play folders. Put the generated lan_menu.viv, lan_host.viv, lan_join.viv, lan_third.viv and lan_fourth.viv alongside each executable. Copy the generated lan_host, lan_join, lan_third and lan_fourth directories there too. Their individual screen files provide role-specific controls after connecting with the original menu already loaded. The menu patch checks the USA source archive and leaves it untouched. Without the generated archive the game keeps its original menu. The public repository omits the original generated code and some release-specific edits. Keep generated files and disc data private.

### LAN graphics

Put the generated lan_hd folder next to each executable. Only connected LAN games use these files. The generator reads the USA campaign and multiplayer level streams and writes separate copies of the multiplayer levels with matching campaign models and textures. It preserves the multiplayer resource IDs, score, objective markers and gameplay data. The HUD uses campaign artwork for the compass, health ring, ammunition and grenades. Unmatched weapons and skins keep their multiplayer assets.

Run `python source/mygame/tests/test_lan_hd.py C:\path\to\DATA lan_hd` to verify the generated HUD bindings and the resource tables for all 15 maps. The first-person arm rig is shared across LAN characters.

To use the original graphics, move lan_hd out of the play folder before launching. Keep generated levels and HUD files private.

The Windows build statically links ENet 1.3.18 from [upstream](https://github.com/lsalzman/enet/tree/v1.3.18). Include [its license](vendor/enet/LICENSE) when distributing the executables.

## Steam Deck and Proton frame pacing

The game detects Wine and Proton at startup. With the 60 FPS setting, it uses the host performance counter and releases the guest CPU during the coarse part of the wait. The OS chooses CPU placement unless you configured pinning. The hitch watchdog still logs stalls but skips suspending threads for stack samples by default. Graphics settings and network protocol are unchanged.

Check play_log.txt for `[PACE] Wine/Proton frame pacing enabled`. To compare against the previous timing path, use Steam launch options `RECOMP_PROTON_PACING=0 %command%`. Remove the option to restore automatic detection. Use `RECOMP_HITCH=1` only when collecting detailed stall diagnostics.

## Dedicated menu timing

Use matching client builds on all PCs and on the optional simulation worker. Setup and character menus poll for replies while continuing to run the local game loop. Direction and button presses are queued in order, then replayed as short presses. The host controls the map and rules. After every seat has loaded, the game consumes local input each frame. The relay orders input by step. Protocol 19 clients target 60 Hz during play and adjust the number of outstanding updates to the measured round trip and delivery rate (4 to 64). Remote movement uses a 17�50 ms interpolation buffer that adapts to packet arrival jitter. Trigger presses and releases are queued separately. Small position corrections are applied over several local frames. TCP and ENet replies are polled without blocking the render loop. During a stall the last remote input expires after 250 ms without a fresh update. Each player controls movement locally after accepting the initial spawn. Latency still delays remote actions and hit confirmation.

Update lan_server.exe as well as every game executable, including any separate simulation worker. The updated server supports resuming a stream with multiple pending steps. For diagnostics only, MOHEA_LOCKSTEP=1 on every participant restores the previous synchronous gameplay path. In play_log.txt the streaming path reports local frames, network steps, pending replies and response time.

## Online movement and sights

ENet clients size the input queue from link acknowledgements. Delivery rate is measured across at least eight updates so that one delayed packet followed by a burst does not immediately shrink the queue. The in-game ping display samples the transport RTT four times per second and smooths brief fluctuations. A TCP connection to the same PC at 127.0.0.1 has zero network hops and uses the minimum input window. Remote TCP uses Windows socket RTT when available and otherwise falls back to relay reply time. Only the display uses this extra smoothing.

For dedicated matches, compare the periodic entries in play_log.txt. **Ping** estimates the connection to the relay. **Reply** includes time waiting for the other seats. **Max gap** is the longest interval without a complete update observed during the reporting period. A high gap with low ping can indicate a stalled peer, lost packet or local frame stall.

ENet receivers flush acknowledgements immediately on both LAN and internet connections. When RTT is at least 60 ms and its variation reaches 12 ms, the sender enables redundancy for two seconds after the last noisy sample. An unacknowledged gameplay update aged 18 to 120 ms can ride in spare room on a later packet. After 50 ms the transport may send that single backup separately. It retains its original sequence number and normal retry timeout. This can increase bandwidth on noisy connections. The feature works with protocol 19. Update clients and relay for coverage in both directions.

Run `python tests/bench_jitter.py` from source/mygame on Windows with GCC to test four local clients. The fourth connects through a loopback UDP proxy. The test progresses from fixed delay to variable delay and then adds packet loss. Output shows median, 95th percentile and maximum values in milliseconds for each phase. It exercises networking without rendering a game.

In streamed LAN and Dedicated matches the host or simulation worker selects the spawn. Each player then moves using their own game physics. A living player never replays the host’s delayed position over current movement. Each death clears the movement history. The new life starts at the authority’s next live spawn.

Gameplay samples trigger transitions separately from button state. Each press stays visible to the guest controller for at least two frames and 20 ms. Local firing begins immediately. The relay sender waits one local sample to distinguish a tap from a held trigger and carries a completed tap in one command. A held trigger stays down until release or the 250 ms input timeout. Direct matches include a rolling press count in the round packet so a later snapshot can recover a missing tap. Weapon cooldowns, semi-automatic actions, reloads and projectile creation remain in the native simulation.

Protocol 19 also sends the equipped inventory definition separately from projectile type. When a remote player's held weapon stays different for three network ticks in the same life, the game equips the matching local primary or sidearm. A missing primary can be restored only for supported multiplayer weapons present in the loaded map's weapon table. Grenades and special items are excluded from this repair. The server trusts the player's choice among these weapons and does not independently verify pickup history.

Protocol 19 includes a life number with movement reports. Install the same game, relay and simulation worker build everywhere. Older versions are incompatible.

The relay reads only the sender’s seat, checks that the player is alive and rejects previous-life reports and nonfinite coordinates. Horizontal travel credit replenishes at 12 metres per second up to 12 metres. Vertical credit replenishes at 32 metres per second up to 32 metres. Bursts share that allowance. On rejection the relay holds the last accepted position. A large invalid jump may leave the others seeing a stationary player until the owner comes back within range or respawns. The relay cannot check wall geometry. Play with trusted peers.

Remote players on observing clients use up to ten timestamped poses. The local playback clock adjusts its buffer between 17 and 50 ms, interpolates facing across the angle wrap and never extrapolates beyond the latest pose. A new life, a large jump, a long interruption or a change of host clears the history. The buffer only affects remote poses. Local movement, trigger input, scores and health do not wait for it. Partial TCP reads are assembled separately from the last complete update.

The movement log reports packet bursts, the bit mask of seats supplying accepted positions, the largest remote position gap and remote physics resets. To test, run and turn during jitter spikes, then stop. Compare the resting positions on both machines.

The online scope is identified by its textured mask and optical centre. The renderer compensates for the different two-player and four-player viewport scales using the output aspect ratio. Weapon zoom and ordinary HUD elements use their existing paths.

Protocol 19 carries each player's pitch and yaw alongside their controller input. Each machine smooths the remote player's pitch and yaw every frame from the owner's samples and suppresses duplicate right-stick turns. The local camera stays unfiltered. Fast turns limit the angular difference to 0.12 radians and respawns reset the filter. This includes mouse turns that never appear in the controller stick data. Each queued aimed trigger press retains its own pitch and yaw through input batching. The first projectile consumes that sample once, so recoil or a turn during the firing animation cannot replace the original aim. Unused samples expire after 200 ms. Subsequent automatic rounds follow live aim. The other machines still simulate projectiles for presentation. Protocol 19 changes the party packet layout. Upgrade every client, relay and simulation worker together.

For online party matches, a remote aimed shot carries the last world step seen and the player positions displayed at input time. The authority checks these against its own recent frames. If the original line passes close to a player and both positions are plausible, it translates the shot direction to account for the change in relative position. The original aim offset is preserved. The shooter's local projectile decides direct bullet contact.

This correction is bounded to 700 ms of history. It skips stale samples, discontinuities, large corrections and close quarters. It is not a rewind of animation, stance or cover and does not predict subsequent movement during bullet flight. Hip fire uses the normal trajectory.

### Direct bullet hits

In streamed LAN and Dedicated matches the shooter's game reports direct player impacts for aimed shots and hip fire. The relay identifies the sender by seat. The host or simulation worker checks the victim's current life, report order, connected seats and damage bounds. It trusts the shooter’s contact without requiring a separate launch record. A modified client can fabricate hits with new serial numbers. It applies the contact through the game's multiplayer damage handler once, even if its own simulated bullet misses. The authority decides health, kills and score. Reports carry no guest addresses or replacement health totals.

Play with trusted peers. The checks cannot prove where a modified client aimed or whether a shot went through cover. A delayed hit can arrive after the victim moves behind cover. A report for a previous life cannot damage a respawned player. Melee, splash damage, environmental hazards, offline splitscreen, legacy direct connections and forced lockstep retain their existing damage paths.

Opponent gunfire fades with distance. Opponent footsteps use the local listener's left/right direction, fade with distance and stop at 24 metres. First-person weapon handling and other movement cues stay local. Cosmetic weapon rotation is suppressed while aiming. Use matching game and simulation worker builds. Run `python source/mygame/tests/test_lan_view.py` to check the projectile hook, independent aiming and reticle anchoring alongside the viewport tests.

Three- and four-player matches can assign controllers in a different order from the actor table. The renderer reads all four camera rectangles before discarding remote views. Only a complete set of distinct quadrants updates the controller assignment used for poses, ammunition, damage and scores. The renderer also expands the local blood and flash overlays and the source rectangle used by screen feedback.

For a long-range check, use an unobstructed lane. Start the remote actor facing away, turn with the shooter's mouse alone, then fire aimed shots. Compare the authority's projectile directions and health with the receiving client's health. Repeat while turning immediately after each tap, then deliberately aim wide before pressing to verify misses. Repeat with the roles reversed and with the players' positions exchanged. In four-player games, check which magazine empties and which player takes damage. Verify that a close grenade flash and a damage tint cover the local frame and leave distant players' screens clear.

For a two-client regression run, use separate game folders and a loopback server. Put a bidirectional UDP delay proxy on the joining client's ENet connection. Test 150 ms each way, then cycle through 25, 240, 60 and 180 ms each way every 250 ms. Compare both positions after short movements and after deaths on different floors. Check that a cross-map spawn needs only one physics reset. Compare trigger presses, projectile creation and magazine counts separately. They can differ during jitter because each client still simulates weapons locally.

### Release verification

Before publishing, close any local server and run `python tests/check_release_server.py path/to/player.zip` from source/mygame on Windows. Use only a trusted build. This launches the server from the archive, checks that its own process binds TCP 27962 and UDP 27963 on all IPv4 interfaces, and tests discovery and connection. A loopback test build must fail this check.
