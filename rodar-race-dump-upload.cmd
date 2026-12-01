@echo off
setlocal
cd /d "%~dp0"
set "GT3_SKIP_OPENING_MOVIE=1"
set "GT3_ARCADE_ENGINE_FALLBACK=1"
set "GT3_CURVE_EMPTY_FALLBACK=1"
rem set "GT3_GS_RACE_FRAME_FALLBACK=1"
set "GT3_GS_RACE_TOP_DIAG=1"
set "GT3_GS_PASS_SUMMARY=1"
set "GT3_AUTO_TRANSITION_RACE=1"
set "GT3_EE_COMPAT_TIME_SLICING=1"
set "GT3_TEST_DUMP_FBP=0,80,160,241,417"
set "GT3_TEST_SCENE_INTERVAL_DUMP=5"
set "GT3_TEST_STOP_SCENE_VSYNC=900"
python -X utf8 "%~dp0testar_prototipo.py" --seconds 420 --label race-pass-summary --stop-when-scene 0x1fcb1a0 --stop-scene-delay 30
