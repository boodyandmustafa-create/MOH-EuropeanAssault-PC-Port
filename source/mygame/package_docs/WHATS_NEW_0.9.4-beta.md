# What's new in 0.9.4-beta

Special thanks to two friends of this project:

- **jaygee241** found the bands round small bright objects and reported small objects and far scenery vanishing. Both are fixed.
  Jaygee also suggested the better raindrops on the screen and the weapon, and inspired the new weapon reflections.
- **skulletan** made the pictures and gave the ideas for the new mouse cursors and the Airborne hit marker, and gave the idea for the
  ring stamina bar.

Thank you also to everyone who opened an issue or sent a crash report.

`F1` opens the settings in the game. Almost every setting below is in the launcher too.

### Play the campaign together, on one PC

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

- **Winter missions** (Russia and Battle of the Bulge): falling snow, wind, visible breath, and footprints pressed into the snow.
  **Snowfall** has seven strengths, from flurries to whiteout, plus Dynamic.
- **Trees:** many more of them in Russia, and new sharper tree pictures in Russia and the Ardennes.

- **Weapon Lighting** is new, in all 11 campaign missions. Highlights from lamps, fires, gunshots and the sun move over the metal as you turn,
  and walls block them. Low, Normal and High use up to 3, 9 and 15 lights.

- **Real raindrops** on the screen and the weapon: they bend the picture, slide, merge and leave trails.
- **Weapon blood**, **Weapon dust** and **Weapon rain** are now three separate settings.

- **Sky** (off by default): drifting clouds, sun, moon and stars. **Sky planes:** fighters, formations and anti-aircraft fire above the battle.
- **Ambient occlusion** (on), and **Contact shadows**, **Specular surfaces** and **Parallax** (off by default): softer corners, shadows
  under objects, sunlight on surfaces and real depth in walls and ground.
- **Lens flare**, **Starburst**, **Light dazzle** and **Lens dirt**, each from 0 to 200%. **Explosion light:** a blast lights up the world round it.

- **Motion blur**, seven **Screen filters** (film grain, a 1940 newsreel and more), and Gamma / Contrast / Brightness / Saturation.

- Fixed: vertical bands round small bright objects in the dark. The game's own glow caused them, and it is now off.

### New ways to fight

- **Air strike:** aim at a place and press **V**. Holt takes out his radio and calls headquarters, and a plane bombs the mark. It can destroy
  tanks. One call, ready again after a minute and a half.

- **Kill camera:** the camera flies beside the enemy you hit, in slow motion. Off / Long shots / Every kill (default), and you choose how often.

- **Dead Eye** (Gameplay > **Adrenaline mode**, off by default): time slows down, you mark your targets, then your soldier fires at each in turn.

- **Third person** (off by default): a camera over the shoulder, with your soldier holding the weapon you carry. **F7** switches it.
- **Player body** (off by default): look down and see your own chest and legs.
- **Moving and aiming:** slide (crouch while sprinting), walk in the scope, reload while aiming, lean at corners by yourself (**Auto lean**) and rest
  the gun on cover (**Weapon mounting**). Sprint while crouched or prone and the soldier stands up and runs.
- **Snipers:** the scope sways with your breathing. Hold **Left Shift** (or press the right stick) to hold your breath.
- **Heal animation:** a morphine syrette or a bandage, depending on your health.
- **Fire mode** for automatic guns: Auto / Burst / Single, key **B**.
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
