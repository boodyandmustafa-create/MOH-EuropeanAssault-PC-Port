@echo off
rem Drag one or more texture pictures (named <16-char hash>_....png) onto this file.
rem The maps + a preview sheet appear in tools\maps_out\<hash>\ (nothing is put in the game).
rem اسحب صورة أو أكثر (اسمها يبدأ بـ 16 حرفاً hash) على هذا الملف. الخرائط والمعاينة في tools\maps_out\<hash>\
rem Options (edit the line below):  --preset concrete|brick|dirt|wood   --strength 1.0   --maps hnr   --install "mods\textures\1_2 - Raid on St. Nazaire"
python "%~dp0make_maps.py" %*
if errorlevel 1 echo.
pause
