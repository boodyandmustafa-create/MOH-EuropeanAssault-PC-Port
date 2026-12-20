## Experimental two-player LAN mode

### Connect from the game menu

Launch MOHEuropeanAssault.exe directly on both PCs. For a same-PC test use one copy in each of the prepared host and join folders. Use identical game data, settings, builds and profiles.

1. Choose the profile, select **Host** below Multiplayer, then **Host Game**. Use the arrow keys or D-pad and R or A. Share the displayed IPv4 address with player 2. Select Back to stop listening.
2. On the other PC select **Join**. Type the host's IPv4 address using digits and periods. Backspace edits it. For the same PC leave 127.0.0.1 unchanged. Select **Join Game**. If hosting on a machine with multiple adapters, check that the address is on the shared network.
3. After the handshake both games enter Player Setup in place. Each keeps its selected profile and starts exchanging synchronized inputs on the existing connection. Press R or A in each window to join and ready both players. Choose the game mode, rules and map on the host.
4. To play offline, use the original Single Player or Multiplayer options. To start over after disconnecting, launch both copies again.

The menu connection uses a version 5 handshake. Update both executables and their menu archives together. Both players must use the menu together or both use the command line below. Open-Menus.cmd opens two independent menus on one PC. Play-Two.cmd still connects automatically.

### Network behavior and command line

Each Windows process runs the game locally. The host supplies controller 1 and the joining process supplies controller 2. Each player sees only their own Player Setup and Game Lobby controls. The host chooses the game mode, map and rules. The joining player waits during match setup and sees the map preview when available. The host marks these frames in the input stream so both games ignore the joining player's match setup input. Both players choose their own team, class and skin where the mode allows, then confirm. During a two-player match each window shows only its own camera in borderless fullscreen. Both cameras still render internally, so each view has half the original frame's vertical resolution. Press F11 or Alt+Enter to toggle fullscreen, or set MOHEA_WINDOWED=1 before launching to start windowed. On one monitor use Alt+Tab to switch players. Each frame waits for both inputs over TCP, so latency or a slow peer reduces the effective frame rate. Use a trusted LAN only. The first connection on TCP 27960 gets the second slot without authentication.

1. Use identical builds, game data, settings and starting profiles. Keep separate working folders for two instances on one PC. Each needs MOHEuropeanAssault.exe, netplay.cmd and game\default.xbe with the rest of the extracted disc.
2. Run `netplay.cmd host` first. Within 90 seconds run `netplay.cmd 127.0.0.1` from the other folder, or substitute the host's IPv4 address on another PC.
3. Use keyboard and mouse on each PC. For a same-PC check, switch focus between windows. Choose the profile on the host and press R in each window to join and confirm in Player Setup. Esc is Start and 3 is Back. Keep settings unchanged during play.
4. Check each play_log.txt for [NET] messages. A lost connection, 30-second I/O timeout, mismatched tick or sustained difference in player count stops the session. Restart both peers to reconnect.

Once both players are active, the joining instance applies host position, aim, matching-weapon ammunition and living-player health corrections each frame. The protocol identifies players by update order. It cannot detect every difference in world state, AI, timers, inventory or random numbers. There is no rollback. Damage, score, pickups and respawns are simulated independently and can diverge. Mouse movement uses the controller aim path. Launch without MOHEA_NET for ordinary offline play.

For the prepared same-PC folders, run Play-Two.cmd from the directory containing host and join. In the host window press Esc, choose the existing profile with the arrow keys and R, then choose Multiplayer. Switch windows to join and ready each player with R. The host chooses the mode and map. Confirm in both windows if the screen goes black while waiting for the other player.

### Network tests

From the repository root run `python source/mygame/tests/test_netplay.py` with MinGW GCC on PATH. This builds the production networking code with scripted input, launches two native processes on loopback, checks both slots for 1,200 ticks and repeats with a deliberate player count mismatch. The test requires no game files.

### Local build

The supplied test folders use the USA image. On a fresh checkout run the following commands from the repository root with Python, Capstone, Visual Studio 2022 C++ and CMake installed. The generation helper consolidates the translation steps and four extra indirect calls used during development. It has not been verified end to end on a clean checkout.

```powershell
python source/mygame/tools/generate_netplay.py C:\path\to\DEFAULT.XBE
python source/mygame/tools/lan_menu.py C:\path\to\DATA\SHARED\UI\FE\mohfe.viv lan_menu.viv
python source/mygame/tools/lan_hd.py C:\path\to\DATA lan_hd
cmake -S source/mygame -B source/mygame/build -G "Visual Studio 17 2022" -A x64 -DRECOMP_REGS_CACHE=OFF
cmake --build source/mygame/build --config Release --target your_game_recomp
```

Copy build\Release\your_game_recomp.exe as MOHEuropeanAssault.exe into both play folders. Put the generated lan_menu.viv, lan_host.viv and lan_join.viv alongside each executable. Copy the generated lan_host and lan_join directories there too. Their individual screen files provide role-specific controls after connecting with the original menu already loaded. The menu patch checks the USA source archive and leaves it untouched. Without the generated archive the game keeps its original menu. The public repository omits the original generated code and some release-specific edits. Keep generated files and disc data private.

### LAN graphics

Put the generated lan_hd folder next to each executable. Only connected LAN games use these files. The generator reads the USA campaign and multiplayer level streams and writes separate copies of the multiplayer levels with matching campaign models and textures. It preserves the multiplayer resource IDs, score, objective markers and gameplay data. The HUD uses campaign artwork for the compass, health ring, ammunition and grenades. Unmatched weapons and skins keep their multiplayer assets.

Run `python source/mygame/tests/test_lan_hd.py C:\path\to\DATA lan_hd` to verify the generated HUD bindings and the resource tables for all 15 maps. The first-person arm rig is shared across LAN characters.

To use the original graphics, move lan_hd out of the play folder before launching. Keep generated levels and HUD files private.
