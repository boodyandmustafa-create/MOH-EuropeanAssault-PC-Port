MAP MAKER / صانع خرائط المواد
==============================
Makes the height (_h), normal (_n) and rough (_r) maps of a texture from its picture, shows you a preview, and only then lets you copy them
into the game. Free, offline, no account, no website.
يصنع خرائط الارتفاع (_h) و Normal (_n) و Rough (_r) لأي texture من صورتها، ويعرض معاينة، ثم تنسخ ما يعجبك إلى اللعبة. مجاني، بدون إنترنت أو حساب.

REQUIREMENTS / المتطلبات
------------------------
 1. Python 3.8 or newer (free, python.org). In the installer tick "Add python.exe to PATH".
    بايثون 3.8 أو أحدث (مجاني من python.org). في المثبّت فعّل "Add python.exe to PATH".
 2. Two free packages, installed once (open Command Prompt):
        pip install pillow numpy
    حزمتان مجانيتان تُثبّتان مرة واحدة (افتح موجّه الأوامر واكتب السطر أعلاه).
 If one is missing the tool says so in English and Arabic and stops. Python, Pillow and numpy are open-source and free to use.
 إن غابت واحدة تقول الأداة ذلك بالإنجليزية والعربية وتتوقف. بايثون و Pillow و numpy برامج مفتوحة المصدر ومجانية.

HOW TO USE (3 steps) / الاستعمال (3 خطوات)
-------------------------------------------
 1. Get the texture's picture: Recomp Settings > Dump textures (PNG) or Extract all textures. The file name starts with the texture's hash:
        3c0f2af318ec8ed5_256x256_f0c.png     (the 16 letters/digits = the hash).
    احصل على صورة الـ texture من "Dump textures" أو "Extract all textures". اسم الملف يبدأ بالـ hash (16 حرفاً).
    You can use a replacement picture you made yourself (higher resolution is better) as long as its name starts with the same hash.
    ويمكنك استعمال صورة استبدال صنعتها بنفسك (الدقة الأعلى أفضل) ما دام اسمها يبدأ بنفس الـ hash.
 2. Drag one or more pictures onto  make_maps.bat . A preview sheet opens for each: original | height | normal | rough | lit by the sun
    with the sun glint. NOTHING is put in the game; the maps are in  maps_out\<hash>\  next to the tool (with preview.png and tiling_check.png).
    اسحب صورة أو أكثر على make_maps.bat. تُفتح معاينة لكل صورة. لا يوضع شيء في اللعبة؛ الخرائط في maps_out\<hash>\.
 3. Like it? Copy the files you want (<hash>_h.png, <hash>_n.png, <hash>_r.png) into  mods\textures  or a sub-folder of it (for example one
    per level: mods\textures\1_2\). Restart the game. Details of what each map does: mods\README_PBR.txt.
    أعجبتك؟ انسخ الملفات التي تريدها إلى mods\textures أو مجلد فرعي (مثلاً مجلد لكل مرحلة) وأعد تشغيل اللعبة.
    Not good? Delete  maps_out\<hash>  and try another preset or strength.
    لم تعجبك؟ احذف المجلد وجرّب preset أو strength آخر.

OPTIONS / الخيارات
------------------
Use them on the command line (python make_maps.py <picture> <options>), or edit the python line in make_maps.bat and add them after %*.
تُكتب في سطر الأوامر، أو عدّل سطر python في make_maps.bat وأضفها بعد %*.

  --preset concrete|brick|dirt|wood   the kind of surface (default concrete):
        concrete  stone, concrete blocks, plaster - the one tested in the game
        brick     thick mortar lines
        dirt      soft lumps, no hard lines (ground, sand)
        wood      long thin grain
  --strength 1.0     the whole effect stronger (1.5) or weaker (0.6): groove depth and the tilt of the normal
  --maps h,n,r       which maps to make (default all three), e.g.  --maps h
  --hash <16 chars>  for a picture whose name has no hash (one picture at a time)
  --install "<folder>"  also copy the maps into that folder, e.g.  --install "mods\textures\1_2 - Raid on St. Nazaire"
  --out "<folder>"   another place instead of maps_out      --no-open   do not open the preview

HOW IT WORKS / كيف تعمل
-----------------------
 height  The game's pictures carry no depth, so the tool looks for what is DARKER than its surroundings (mortar lines, cracks, pits) and
         makes those low and everything else high, then smooths it so grain does not become holes. White = the surface, black = a groove.
         الأداة تبحث عن الأجزاء الأغمق من محيطها (الفواصل، الشقوق، الحفر) فتجعلها منخفضة، والباقي عالياً، ثم تنعّم النتيجة.
 normal  Computed from the height: the slope of the surface at every pixel, written as colours (OpenGL style, green = up).
         تُحسب من الارتفاع: ميل السطح في كل بكسل بنمط OpenGL (الأخضر = للأعلى).
 rough   Matte by default; dirty (dark) areas and grooves a little rougher. It is kept between 0.55 and 0.95 on purpose: a dark rough map
         makes the surface a white mirror. The preview shows the sun glint so you see what it does.
         خشن افتراضياً، والأماكن الداكنة والأخاديد أخشن قليلاً. تبقى بين 0.55 و0.95 عمداً لأن الخريطة الداكنة تجعل السطح مرآة بيضاء.
 Every map wraps around the edges, so it tiles without a seam (tiling_check.png shows the picture repeated 2x2; a seam that is already in the
 source picture stays there).
 الخرائط تلتف عند الحواف فلا يظهر خط عند تكرار الـ texture (إن كان الخط في الصورة الأصلية يبقى).

NOTES AND LIMITS / ملاحظات وحدود
--------------------------------
 * Best on flat surfaces with lines and cracks: walls, floors, stone, concrete, bricks, ground. Check the preview every time.
   الأفضل للأسطح المسطحة ذات الخطوط والشقوق: جدران، أرضيات، حجارة، خرسانة، طوب، تراب. انظر المعاينة دائماً.
 * Pictures with drawings, writing or baked lighting (signs, posters, doors with painted detail) give wrong bumps: bright paint becomes a
   bump, dark paint a hole. Leave those, or paint the height by hand.
   الصور التي فيها رسم أو كتابة أو إضاءة مخبوزة تعطي بروزات خاطئة؛ اتركها أو ارسم الارتفاع يدوياً.
 * The game applies the maps to the opaque world only (walls, floors, ground, solid props) - not soldiers, weapons, sky, HUD or see-through
   parts (fences, leaves, glass). Small moving props (crates) may not be affected.
   اللعبة تطبّق الخرائط على العالم الصلب فقط، وليس الجنود أو الأسلحة أو السماء أو الواجهة أو الأجزاء الشفافة.
 * Metallic (_m) and emissive (_e) are NOT made: the tool cannot know what is metal or what glows, and an all-black file does nothing (an
   emissive file even costs frames). Paint them by hand (white only where it is metal / glows) in GIMP or Krita.
   لا تصنع الأداة metallic و emissive لأنها لا تعرف ما هو معدن أو متوهج؛ ارسمهما يدوياً.
 * The maps are a good start, not a final art asset: you can open the PNGs in GIMP / Krita and improve them.
   الخرائط بداية جيدة وليست النتيجة النهائية؛ يمكنك تحسينها في GIMP أو Krita.
 * Needs a game version that reads the  <hash>_h / _n / _r  names (0.9.4 and later). Older versions read such files as plain pictures.
   تحتاج إصدار اللعبة 0.9.4 أو أحدث الذي يقرأ هذه التسمية؛ الإصدارات الأقدم تقرؤها كصور عادية.
