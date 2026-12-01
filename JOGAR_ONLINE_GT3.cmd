@echo off
setlocal
cd /d "%~dp0jogo\1d3a9010cda8"

set "GT3_GS_DISPLAY_HEIGHT=448"
set "GT3_DRIVING_CONTROLS=1"
set "GT3_NO_GAME_FALLBACKS=1"
set "GT3_GPU_RENDER=1"
set "GT3_GPU_SCALE=3"
set "GT3_SKIP_OPENING_MOVIE=1"
set "PS2_ISO_OVERLAY_DIR=%~dp0traducao_ptbr\overlay"
set "GT3_CRASH_LOG=%~dp0logs\ultimo_crash_online.log"
set "GT3_HANG_LOG=%~dp0logs\ultimo_hang_online.log"
set "PS2_ILINK_NET=1"

if /I "%~1"=="_p1" goto LOCAL_P1
if /I "%~1"=="_p2" goto LOCAL_P2

cls
echo ===============================================================================
echo    GRAN TURISMO 3 A-SPEC - MODO ONLINE (i.Link Battle via UDP/IP) [PT-BR]
echo ===============================================================================
echo  Multiplayer SEM TELA DIVIDIDA (cada jogador na sua propria tela em 100%% HD!)
echo  Como jogar dentro do jogo:
echo    Modo Arcade -^> Batalha i.Link (i.Link Battle)
echo    (Para jogar pela Internet, use Radmin VPN, ZeroTier, Hamachi ou porta UDP 13940)
echo ===============================================================================
echo.
echo   [1] Criar Sala (Host)           - Porta UDP 13940 (aguarda jogadores)
echo   [2] Entrar em Sala (Cliente)    - Conectar ao IP do Host
echo   [3] Teste Local (2 Janelas)     - Abre 2 instancias conectadas neste PC
echo   [0] Sair
echo.
set /p "OPCAO=Escolha uma opcao (1, 2, 3 ou 0): "

if "%OPCAO%"=="1" goto HOST
if "%OPCAO%"=="2" goto CLIENT
if "%OPCAO%"=="3" goto LOCAL2P
goto END

:HOST
set "PS2_ILINK_PORT=13940"
set "PS2_ILINK_PEERS="
echo.
echo [ONLINE] Criando sala HOST na porta UDP 13940...
echo [ONLINE] Passe seu IP (LAN ou Radmin VPN/ZeroTier) para seus amigos!
echo [ONLINE] Dentro do jogo, entre em: Modo Arcade -^> Batalha i.Link
echo.
"%~dp0build\ps2xRuntime\ps2EntryRunner.exe" "%~dp0jogo\1d3a9010cda8\core-refinado.elf" "%~dp0jogo\disco\Gran Turismo 3 PAL v1.00.iso"
if errorlevel 1 (
    echo [GT3] O jogo encerrou com erro (codigo %errorlevel%).
    pause
)
goto END

:CLIENT
echo.
set /p "HOST_IP=Digite o IP do Host (ex: 192.168.1.10 ou 26.x.x.x): "
if "%HOST_IP%"=="" set "HOST_IP=127.0.0.1"
set "PS2_ILINK_PORT=13941"
set "PS2_ILINK_PEERS=%HOST_IP%:13940"
echo.
echo [ONLINE] Conectando ao Host %PS2_ILINK_PEERS% (porta local UDP %PS2_ILINK_PORT%)...
echo [ONLINE] Dentro do jogo, entre em: Modo Arcade -^> Batalha i.Link
echo.
"%~dp0build\ps2xRuntime\ps2EntryRunner.exe" "%~dp0jogo\1d3a9010cda8\core-refinado.elf" "%~dp0jogo\disco\Gran Turismo 3 PAL v1.00.iso"
if errorlevel 1 (
    echo [GT3] O jogo encerrou com erro (codigo %errorlevel%).
    pause
)
goto END

:LOCAL2P
echo.
echo [ONLINE] Iniciando 2 instancias conectadas localmente (127.0.0.1:13940 ^<^-^> 13941)...
echo [ONLINE] Nas duas janelas, va em: Modo Arcade -^> Batalha i.Link
echo.
start "GT3 Online - Jogador 1 (Host 13940)" cmd /c ""%~f0" _p1"
timeout /t 2 /nobreak >nul
start "GT3 Online - Jogador 2 (Cliente 13941)" cmd /c ""%~f0" _p2"
goto END

:LOCAL_P1
set "PS2_ILINK_PORT=13940"
set "PS2_ILINK_PEERS=127.0.0.1:13941"
set "PS2_ILINK_LOG=1"
set "PS2_ILINK_LOG_FILE=%~dp0logs\ilink_p1.log"
set "GT3_GPU_SCALE=2"
set "GT3_CRASH_LOG=%~dp0logs\ultimo_crash_online_p1.log"
set "GT3_HANG_LOG=%~dp0logs\ultimo_hang_online_p1.log"
if exist "%PS2_ILINK_LOG_FILE%" del /f /q "%PS2_ILINK_LOG_FILE%" >nul 2>&1
echo [ONLINE P1] Host porta UDP 13940 ^<^-^> 127.0.0.1:13941
"%~dp0build\ps2xRuntime\ps2EntryRunner.exe" "%~dp0jogo\1d3a9010cda8\core-refinado.elf" "%~dp0jogo\disco\Gran Turismo 3 PAL v1.00.iso"
if errorlevel 1 pause
goto END

:LOCAL_P2
set "PS2_ILINK_PORT=13941"
set "PS2_ILINK_PEERS=127.0.0.1:13940"
set "PS2_ILINK_LOG=1"
set "PS2_ILINK_LOG_FILE=%~dp0logs\ilink_p2.log"
set "GT3_GPU_SCALE=2"
set "GT3_CRASH_LOG=%~dp0logs\ultimo_crash_online_p2.log"
set "GT3_HANG_LOG=%~dp0logs\ultimo_hang_online_p2.log"
if exist "%PS2_ILINK_LOG_FILE%" del /f /q "%PS2_ILINK_LOG_FILE%" >nul 2>&1
echo [ONLINE P2] Cliente porta UDP 13941 ^<^-^> 127.0.0.1:13940
"%~dp0build\ps2xRuntime\ps2EntryRunner.exe" "%~dp0jogo\1d3a9010cda8\core-refinado.elf" "%~dp0jogo\disco\Gran Turismo 3 PAL v1.00.iso"
if errorlevel 1 pause
goto END

:END
endlocal
