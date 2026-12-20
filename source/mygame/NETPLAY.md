## Experimental LAN mode • protocol 8

### Connect from the game menu

Use matching builds and USA data in separate folders. Graphics settings are local. For a same-PC test run Open-Menus.cmd and use Alt+Tab to switch windows.

1. Select your profile, **Host**, then **Host Game**. The first connection takes the second slot. Use a trusted network.
2. Choose **Join** on the other PC. Discovery shows the computer name, occupancy and ping. Use Left or Right to select a host and confirm **Join Game**. If broadcast is unavailable, type the host IPv4 address. Use 127.0.0.1 on the same PC. Set MOHEA_NAME before launch to override the computer name.
3. The game registers both players automatically. The host selects mode, rules and map after connection. The joining player waits during setup. Each player chooses their character privately and confirms with R or A. Back cancels readiness. The host confirms again to start the countdown.
4. During play, Escape or Start opens local settings while the match continues. Tab requests the host's observed deaths and ping. Press F7 to toggle a rematch vote. The host can press F8 for a rematch or F9 to return both players to game setup to select the next map. F10 leaves the session. Use F11 or Alt+Enter for fullscreen. Set MOHEA_WINDOWED=1 to start windowed.
5. Single Player and Splitscreen remain offline options.

Direct matches use UDP 27961 for discovery, TCP 27960 for reliable traffic and UDP 27960 for gameplay snapshots. Set MOHEA_TCP_ONLY=1 on both PCs to disable UDP snapshots. The game prepares every camera, then the renderer expands the local viewport and skips remote views.

### Two or four players through a server

1. Put lan_server.exe, Start-Server.cmd and lan_server.ini together. Set Players to 2 or 4, choose Name and optionally Password, then run Start-Server.cmd. The console accepts `kick 1` through `kick 4` and `stop`. Restart to apply configuration changes.
2. On each PC choose Join and select the server. A star indicates password protection. Alternatively launch Join-Server.cmd with its IPv4 address. The server uses TCP 27962 and advertises over UDP 27963. Allow the relevant ports on the trusted private network only.
3. Fill every configured seat. The first connected player sets up the match. Each PC uses its own profile, character selector and camera. The server sends a shared time step and collects inputs each tick, so the slowest PC limits the group. The elected player supplies actor corrections. The server itself runs no game simulation.
4. During a four-player round the next connected player takes over if the leader drops and at least two players remain. Empty seats receive neutral input. An incomplete party ends when it leaves gameplay. Start a new session to replace players. Mid-round joins and reconnection are unavailable.

Set MOHEA_PASSWORD before launching each password-protected client or direct menu host. Set MOHEA_SERVER_NAME to name a direct host. The legacy netplay.cmd host path has no password protection. Use a trusted LAN. Session traffic is unencrypted. All participants need matching protocol 8 binaries and menus.


### Network behavior and command line

Menus exchange one input per tick. Gameplay uses independent simulation rates and nonblocking snapshots. The host supplies controller 1, the joining instance controller 2. The client predicts local movement and smooths small host corrections. Large position differences snap to the host.
1. Use identical builds, game data and starting profiles. Keep separate working folders for two instances on one PC. Each needs MOHEuropeanAssault.exe, netplay.cmd and game\default.xbe with the rest of the extracted disc.
2. Run `netplay.cmd host` first. Within 90 seconds run `netplay.cmd 127.0.0.1` from the other folder, or substitute the host's IPv4 address on another PC.
3. Use keyboard and mouse on each PC. For a same-PC check, switch focus between windows. Choose the profile on the host. Confirm your character after automatic player registration. Esc is Start and 3 is Back.
4. Check play_log.txt for [NET] messages. A closed connection, invalid packet or sustained player count mismatch ends the session. The gameplay receive timeout is 12 seconds and blocking menu I/O uses 30 seconds.

Once both players are active, the joining instance applies host position, aim, matching-weapon ammunition and living-player health corrections each frame. The protocol orders players using the local controller table. It cannot detect every difference in world state, AI, timers, inventory or random numbers. The client attempts to match up to four live grenades by definition, position and remaining fuse time. Missing projectiles and explosions are not recreated. There is no rollback. The client filters damage through the latest host health and forwards a transition to zero to the game health setter. Kill attribution, respawn timing, pickups, objectives and scores still rely on local game logic and can diverge. Tab counts observed transitions to zero. It cannot distinguish kills from suicides. Mouse movement uses the controller aim path. Launch without MOHEA_NET for ordinary offline play.

For the prepared same-PC folders, run Play-Two.cmd from the directory containing host and join. In the host window press Esc and choose the existing profile with the arrow keys and R. The host chooses the mode and map. Switch windows to ready each player with R, then confirm again on the host.

### Network tests

From the repository root run `python source/mygame/tests/test_netplay.py` with MinGW GCC on PATH. This builds the production networking code with scripted input, launches two native processes on loopback, checks both slots for 1,200 ticks and repeats with a deliberate player count mismatch. The test requires no game files. It also tests ready cancellation, host confirmation, matching ammunition, simulated grenade corrections, one death notification per health transition, unequal update rates, a return to menu traffic, disconnect and UDP discovery with a TCP handshake.

### Local build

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
