@echo off
setlocal
cd /d "%~dp0"

set "CFG_HTTP=gt3-nativo-online-br.fly.dev:80"
set "CFG_UDP=wap-donations.tun.ply.gg:42269"
if exist "%~dp0online\server_address.txt" (
    for /f "usebackq eol=# tokens=1,* delims==" %%A in ("%~dp0online\server_address.txt") do (
        if /I "%%A"=="HTTP_SERVER" if not "%%B"=="" set "CFG_HTTP=%%B"
        if /I "%%A"=="UDP_RELAY" if not "%%B"=="" set "CFG_UDP=%%B"
    )
)

echo ===============================================================================
echo                GRAN TURISMO 3 A-SPEC - MODO ONLINE (PT-BR)
echo ===============================================================================
echo  Hub Online 24h: %CFG_HTTP%
echo  Relay UDP:      %CFG_UDP%
echo  Dentro do jogo, entre em: MODO ARCADE -^> MODO ONLINE
echo ===============================================================================
echo.

cd /d "%~dp0jogo\1d3a9010cda8"
set "GT3_GS_DISPLAY_HEIGHT=448"
set "GT3_DRIVING_CONTROLS=1"
set "GT3_NO_GAME_FALLBACKS=1"
set "GT3_GPU_RENDER=1"
set "GT3_GPU_SCALE=3"
set "GT3_SKIP_OPENING_MOVIE=1"
set "PS2_ISO_OVERLAY_DIR=%~dp0traducao_ptbr\overlay"
set "PS2_ILINK_NET=1"
set "PS2_ILINK_PORT=0"
set "PS2_ILINK_PEERS=%CFG_UDP%"
set "GT3_ONLINE_SERVER=%CFG_HTTP%"

"%~dp0build\ps2xRuntime\ps2EntryRunner.exe" "%~dp0jogo\1d3a9010cda8\core-refinado.elf" "%~dp0jogo\disco\Gran Turismo 3 PAL v1.00.iso"
if errorlevel 1 (
    echo.
    echo [GT3] O jogo encerrou com codigo %errorlevel%.
    pause
)
endlocal
