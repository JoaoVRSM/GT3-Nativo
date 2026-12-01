@echo off
setlocal
cd /d "%~dp0"

cls
echo ===============================================================================
echo    GRAN TURISMO 3 ONLINE - ATIVAR RELAY DE CORRIDA (playit.gg Brasil)
echo ===============================================================================
echo  O Hub Online (contas, loja, garagem, ranking) ja fica 24h na nuvem (Fly.io)!
echo  Deixe esta janela aberta apenas enquanto estiver jogando corridas com amigos
echo  para manter o Relay UDP (wap-donations.tun.ply.gg:42269) ativo.
echo ===============================================================================
echo.

start "GT3 UDP Relay (13950)" /min python -m online.server --host 127.0.0.1 --port 8765 --udp-relay-port 13950
timeout /t 1 /nobreak >nul
"%~dp0ferramentas\playit\playit-cli.exe" --stdout
pause
endlocal
