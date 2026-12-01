@echo off
setlocal
cd /d "%~dp0"
set "GT3_SKIP_OPENING_MOVIE=1"
set "GT3_ARCADE_ENGINE_FALLBACK=1"
set "GT3_CURVE_EMPTY_FALLBACK=1"
set "GT3_GS_RACE_FRAME_FALLBACK=1"
set "GT3_GS_RACE_TOP_DIAG=1"
set "GT3_EE_COMPAT_TIME_SLICING=1"
"C:\Users\João\AppData\Local\Programs\Python\Python310\python.exe" -X utf8 "%~dp0testar_prototipo.py" --seconds 360 --label race-clut-cache-raw-retry --start-at 68 --confirm-at 125 --confirm-repeat 5 --stop-when-scene 0x1fcb1a0 --stop-scene-delay 30
