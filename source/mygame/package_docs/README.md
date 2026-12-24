# Medal of Honor: European Assault — Remastered (PC port)

<a href="https://recomplauncher.com/game/moh-europeanassault-pc-port"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**Version 0.9.4-beta** · Windows 10/11 64-bit · unofficial fan project

A native Windows port of *Medal of Honor: European Assault* (Xbox), made by statically
recompiling the game's own program (`DEFAULT.XBE`) to a PC executable. It is **not an emulator**.
**The game itself is not included** — you need your own copy.

> Not affiliated with, endorsed by or sponsored by Electronic Arts. *Medal of Honor* and *European Assault*
> are trademarks of Electronic Arts Inc. See [NOTICE.txt](NOTICE.txt).

## What's new in 0.9.4-beta

- **Setup program:** one smaller download that installs the port, updates an older copy and can remove it again. See [Install](#install).
- **Install from ISO:** the launcher installs the game files straight from the disc image of your own copy (button, drag and drop, or
  found by itself next to `Launcher.exe`). See [Install](#install).
- **Campaign co-op:** two players on one PC in split screen. Campaign co-op is local only. For competitive matches, choose **Online** for LAN or dedicated play. F1 > Controls > **Co-op campaign**, then *Apply and restart*.
- **All 23 weapons and grenades in all 11 campaign missions**, placed with the Map editor. Prepare the missions you want once in the
  launcher's *Advanced* tab: they are made from your own game files, without internet.
- **Launcher:** 72 more settings that were only in the in-game menu.
- **Winter and rain:** falling snow, wind, visible breath and footprints; rain drops that slide, merge and bend the picture.
- **Light and picture:** new Weapon Lighting, ambient occlusion, contact shadows, specular surfaces, parallax, motion blur,
  screen filters, and a sky with clouds, moon and stars. Denser trees in Russia and the Ardennes.
- **Blood:** 3D puffs, blood that runs down walls, pools that spread and dry, dismemberment and gibs. Every part has its own row.
- **Camera:** Kill camera, third person, and your own body when you look down.
- **Combat:** Dead Eye adrenaline mode, combat messages with a melee counter, smoke grenades, air strike, manual reload, weight,
  friendly fire, heal animation.
- **Sound:** room echo, bullet whiz, HRTF for headphones, Holt's squad orders.
- **HUD and menus:** Customize HUD, new crosshairs and mouse cursors, search (`Ctrl+F`) in F1 and in the launcher.
- **Fixed:** black ground and heavy frame drops after several missions in one session.
- **Folders:** everything the port adds now lives in `mods\recomp`. `mods\textures` is empty and only for your own pictures, which win over
  ours. The game and the launcher have their own icons.

Many of these are off by default or can be turned off. Details: [WHATS_NEW_0.9.4-beta.md](WHATS_NEW_0.9.4-beta.md).
What was new in the older versions: [Releases](https://github.com/boodyandmustafa-create/MOH-EuropeanAssault-PC-Port/releases).

## What you get

- Native 16:9 / widescreen rendering (Direct3D 11), any resolution up to 4K, FOV and draw distance options
- 30 to 240 fps: 60 to 165 run well on the author's PC (RTX 4060), 240 and weaker PCs can stutter in busy scenes
- Mouse and keyboard with full key binding (and gamepad support), native mouse aim
- Sharper menu / HUD / subtitle fonts (English), keyboard / Xbox / PlayStation button prompts
- Arabic language pack (experimental, partial translation, right-to-left menus)
- Extras (all optional, in the launcher's *Extras* tab): more blood, screen blood / dirt / rain effects,
  no weapon recoil / spread, sprint, cutscene skip
- Texture mods: drop a PNG into `mods\textures` and it replaces the game's texture
- A launcher with English and Arabic UI

## Requirements

- Windows 10 or 11, 64-bit; a GPU with Direct3D 11 (feature level 11.0)
- [Microsoft Visual C++ Redistributable 2015-2022 (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)
  (if Windows says `vcruntime140.dll` / `MSVCP140.dll` is missing)
- Your own copy of **Medal of Honor: European Assault for Xbox**. The USA and the European versions both work.

## Install

1. Get the port, in one of two ways:
   - **Setup (recommended, the smaller download):** run `MOH-EuropeanAssault-PC-Port-0.9.4-beta-Setup.exe`, choose a folder and press *Install*.
     Run it on an older copy to update it: your settings, saves, game files and own mods stay. To remove the port, use Windows *Apps* or
     `Uninstall.exe` in its folder.
   - **ZIP:** unzip it anywhere you can write to (not `Program Files`).

   Both hold the same version. To be small, Setup keeps the sounds and the new tree pictures at high quality instead of bit for bit;
   the ZIP has the original files.
2. Run **`Launcher.exe`** and press **INSTALL FROM ISO**, then choose the disc image (ISO) of your own copy. You can also
   drop the ISO on the launcher window, or put it next to `Launcher.exe` and it is found by itself. Full disc images and
   trimmed XISO images both work. It needs about 1.8 GB of free space; the ISO is only read, and you can delete it afterwards.
   Already unpacked? Copy the files yourself instead, so that you have `game\DEFAULT.XBE`, `game\DATA\...` and
   `game\EAGLRM.O`. (If some of them were there already when you install from an ISO, the old ones are kept in a
   `game_backup_...` folder.)
3. The *Play* page shows green dots when everything was found and the game version is
   recognised. Choose your settings, press **PLAY**.
4. The first start (and every new area) compiles shaders: short stutters are normal and go away
   (they are cached in `shader_cache\`).

You can also start `MOHEuropeanAssault.exe` directly: it reads the same `recomp_settings.ini` the launcher writes.

## Settings

Everything is in the launcher (Game, Controls, Mods, Extras, Advanced tabs) and also inside the game:
*Options → Credits* opens the **Recomp Settings** screen (`F1` opens it from any menu). `F11` / `Alt+Enter`
toggle fullscreen, `F9` turns replaced textures On/Off, and `F12` saves a screenshot to `screenshots\`. A fresh package starts at 60 fps with the
picture size taken from your screen; the launcher's *Game* tab has two presets (Balanced / High performance).

## Mods

See [`mods\README.txt`](mods/README.txt) and [`mods\README_TEXTURES.txt`](mods/README_TEXTURES.txt).
The launcher's *Mods* tab opens the folders. Language packs live in `languages\<name>`.

## Problems

Please report them on the [Issues page](https://github.com/boodyandmustafa-create/MOH-EuropeanAssault-PC-Port/issues)
(or the launcher's **Report a problem** button, which copies your system info and opens the folder with `play_log.txt` selected). Attach `play_log.txt` (and `play_log_prev.txt`) from the game folder
and say which game version / GPU / Windows you use. Known problems are listed in
[KNOWN_ISSUES.txt](KNOWN_ISSUES.txt).

The executables are unsigned, so Windows SmartScreen or an antivirus may warn about them (false positive for
a new, unsigned program). The SHA-256 of both downloads is on the release page.

## Credits

- Medal of Honor: European Assault © Electronic Arts. Cover art, the launcher music (a menu track of the game), the
  menu cursor and the weapon data for "all weapons" (`mods\recomp\levelpatch`) are or contain EA's property.
- **xboxrecomp** by sp00nz (MIT) — the Xbox recompilation toolkit: <https://github.com/sp00nznet/xboxrecomp>
- **xemu** (LGPL-2.1+; espes, Jannik Vogel, Matt Borgerson and contributors) — NV2A / APU code: <https://github.com/xemu-project/xemu>
- **xdvdfs** by antangelo — Xbox ISO unpacking: <https://github.com/antangelo/xdvdfs>
- Written and debugged together with **Claude Code** (Anthropic): <https://claude.com/claude-code>
- Microsoft DirectX 11, XAudio2, GDI+

## License

The source code (project page, folder source/) is MIT. This download package is free to use for personal, non-commercial purposes, provided unchanged with all credits. See
[LICENSE.txt](LICENSE.txt) (the LGPL parts are covered by [SOURCE.txt](SOURCE.txt)).

---

# العربية

**ميدل أوف أونر: يوروبيان أسولت — ريماسترد (نسخة الحاسوب)** · الإصدار 0.9.4-beta · مشروع معجبين غير رسمي

نسخة أصلية لويندوز من اللعبة (إكس بوكس) مصنوعة بإعادة ترجمة برنامج اللعبة نفسه إلى
تنفيذي للحاسوب. **ليست محاكياً. واللعبة نفسها غير مرفقة** — تحتاج نسختك الخاصة.

**التثبيت**
1. احصل على النسخة بإحدى طريقتين:
   - **Setup (الأفضل، والتحميل أصغر):** شغّل `MOH-EuropeanAssault-PC-Port-0.9.4-beta-Setup.exe` واختر المجلد ثم اضغط *تثبيت*. وإن شغّلته على نسخة
     قديمة فسيحدّثها، وتبقى إعداداتك وحفظك وملفات اللعبة وموداتك. للإزالة استعمل قائمة التطبيقات في ويندوز أو `Uninstall.exe` في المجلد.
   - **ZIP:** فك الضغط في أي مجلد تقدر الكتابة فيه (ليس `Program Files`).

   النسختان من الإصدار نفسه. ولتصغير الحجم يحفظ Setup الأصوات وصور الأشجار الجديدة بجودة عالية وليست مطابقة تماماً، أما الـ ZIP ففيه الملفات الأصلية.
2. شغّل **`Launcher.exe`** (فيه زر العربية أسفل اليسار) واضغط **تثبيت من ISO** ثم اختر صورة القرص من نسختك، أو اسحبها إلى
   نافذة اللانشر، أو ضعها بجانب `Launcher.exe` ليجدها وحده. يلزم حوالي 1.8 GB من المساحة الفارغة، ويمكنك حذف الـ ISO بعدها.
   إن كانت ملفاتك مستخرجة مسبقًا فانسخها بنفسك بحيث يوجد `game\DEFAULT.XBE` و`game\DATA` و`game\EAGLRM.O`.
3. اضبط الخيارات ثم اضغط **PLAY / العب**.
4. أول تشغيل يبني الشيدرز فقد تلاحظ تقطعات بسيطة تزول لاحقاً.

إن ظهرت رسالة نقص `vcruntime140.dll` ثبّت [Visual C++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe).

**المشاكل:** أبلغ عنها في [صفحة Issues](https://github.com/boodyandmustafa-create/MOH-EuropeanAssault-PC-Port/issues)
وأرفق الملف `play_log.txt`. التحذيرات من SmartScreen أو مضاد الفيروسات متوقعة لأن الملفات غير موقّعة.

**ملاحظات:** من 60 حتى 165 إطاراً تعمل جيداً على جهاز المطوّر (RTX 4060)، وقد تتقطع 240 إطاراً والأجهزة الأضعف. الترجمة العربية تجريبية وجزئية.

## الجديد في 0.9.4-beta

- **برنامج Setup:** تحميل واحد أصغر يثبّت النسخة، ويحدّث نسخة قديمة، ويمكنه إزالتها.
- **التثبيت من ISO:** يثبّت اللانشر ملفات اللعبة مباشرة من صورة القرص الخاصة بنسختك (زر، أو سحب وإفلات، أو يجدها وحده بجانب `Launcher.exe`).
- **الحملة التعاونية:** لاعبان على حاسوب واحد بشاشة مقسومة. من F1 > Controls > **Co-op campaign** ثم *Apply and restart*.
- **كل الأسلحة والقنابل (23) في مراحل الحملة الـ11** عبر محرر الخرائط. جهّز المراحل التي تريدها مرة واحدة من تبويب المتقدم في اللانشر:
  تُصنع من ملفات نسختك وبدون إنترنت.
- **اللانشر:** 72 إعداداً إضافياً كانت موجودة داخل اللعبة فقط.
- **الشتاء والمطر:** ثلج يتساقط ورياح وبخار أنفاس وآثار أقدام، وقطرات مطر تنزلق وتندمج وتكسر الصورة.
- **الإضاءة والصورة:** إضاءة سلاح جديدة، وانسداد محيطي، وظلال تماس، وأسطح لامعة، وعمق للأسطح، وضبابية حركة، وفلاتر شاشة، وسماء بغيوم وقمر
  ونجوم. وأشجار أكثف في روسيا والأردين.
- **الدم:** نفثات ثلاثية الأبعاد، ودم يسيل على الجدران، وبرك تنتشر وتجف، وتقطيع أوصال وأشلاء. لكل جزء خياره.
- **الكاميرا:** كاميرا القتل، ومنظور الشخص الثالث، وجسمك عند النظر إلى الأسفل.
- **القتال:** وضع Dead Eye للأدرينالين، ورسائل القتال مع صد الهجوم القريب، وقنابل دخانية، وقصف جوي، وإعادة تعبئة يدوية، ووزن، ونيران صديقة،
  وحركة العلاج.
- **الصوت:** صدى الأماكن، وصفير الرصاص القريب، وHRTF للسماعات، وأوامر هولت الصوتية.
- **الشاشة والقوائم:** تخصيص عناصر الشاشة (HUD)، ومؤشرات تصويب وفأرة جديدة، وبحث (`Ctrl+F`) في F1 وفي اللانشر.
- **إصلاح:** الأرض السوداء والهبوط الحاد في الإطارات بعد عدة مراحل في جلسة واحدة.
- **المجلدات:** كل ما يضيفه هذا الإصدار موجود في `mods\recomp`. مجلد `mods\textures` فارغ ومخصص لصورك أنت، وصورك تغلب صورنا. وللعبة وللانشر
  أيقونة خاصة بكل منهما.

كثير من هذه الخيارات مطفأ افتراضياً أو يمكن إطفاؤه. التفاصيل: [WHATS_NEW_0.9.4-beta.ar.md](WHATS_NEW_0.9.4-beta.ar.md).
الجديد في الإصدارات الأقدم: [صفحة الإصدارات](https://github.com/boodyandmustafa-create/MOH-EuropeanAssault-PC-Port/releases).
