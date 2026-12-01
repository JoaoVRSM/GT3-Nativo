@echo off
setlocal
cd /d "%~dp0jogo\1d3a9010cda8"

cls
echo ===============================================================================
echo        GRAN TURISMO 3 A-SPEC - RECOMPILACAO NATIVA (PS2) [PT-BR]
echo ===============================================================================
echo  Idioma:    Portugues do Brasil (Overlay nao-destrutivo em traducao_ptbr)
echo  Resolucao: GPU OpenGL 3.3 HD 3x (1920x1344 MSAA 4x + AF 16x) na Placa de Video
echo  Taxa de Quadros: alvo de 60 FPS (GS Assincrono + GPU Hardware)
echo  Audio: SPU2 / WASAPI experimental
echo.
echo  --- CONTROLES (TECLADO) ---
echo   Menus:           Setas (Navegar) / X ou W (Confirmar) / C ou Esc (Voltar)
echo   Acelerar:        W ou X
echo   Frear / Re:      S ou Z
echo   Virar:           A / D  (ou Setas Esquerda / Direita)
echo   Freio de Mao:    Espaco ou C
echo   Mudar Camera:    V
echo   Marchas:         Q (Descer) / E (Subir)  [L2/R2: Shift Esq/1 e Shift Dir/3]
echo   Start / Pausar:  Enter  [Select: Tab]
echo   Filtro Grafico:  F9 (Lanczos-2+CAS / FXAA+Bicubic / Pixel 1:1)
echo   Resolucao GPU:   F10 (GPU 3x HD / 4x Ultra / 2x HD / CPU)
echo   Tela Cheia:      F11 ou Alt + Enter
echo.
echo  --- CONTROLES (CONTROLE XBOX / PS) ---
echo   Direcao:         Analogico Esquerdo ou D-Pad
echo   Acelerar:        A (Xbox) / Cruz (PS) ou Gatilho Direito (RT/R2)
echo   Frear / Re:      X (Xbox) / Quadrado (PS) ou Gatilho Esquerdo (LT/L2)
echo   Freio de Mao:    B (Xbox) / Circulo (PS)
echo   Mudar Camera:    Y (Xbox) / Triangulo (PS)
echo   Marchas:         LB/L1 (Descer) / RB/R1 (Subir)
echo   Start:           Botao Menu / Start
echo ===============================================================================
if /I "%~1"=="corrida" (
    echo  Arcade automatico: aguarde a selecao da pista e do carro.
    echo  Na largada o teclado e o controle passam para voce.
    echo  Pressione F8 para assumir o controle antes da largada.
    set "GT3_ARCADE_QUICK_START=1"
)
echo  Iniciando jogo em PT-BR...
echo.

set "GT3_GS_DISPLAY_HEIGHT=448"
set "GT3_DRIVING_CONTROLS=1"
set "GT3_NO_GAME_FALLBACKS=1"
set "GT3_GPU_RENDER=1"
set "GT3_GPU_SCALE=3"
set "PS2_ISO_OVERLAY_DIR=%~dp0traducao_ptbr\overlay"
set "GT3_CRASH_LOG=%~dp0logs\ultimo_crash.log"
set "GT3_HANG_LOG=%~dp0logs\ultimo_hang.log"

"%~dp0build\ps2xRuntime\ps2EntryRunner.exe" "%~dp0jogo\1d3a9010cda8\core-refinado.elf" "%~dp0jogo\disco\Gran Turismo 3 PAL v1.00.iso"
if errorlevel 1 (
    echo.
    echo [GT3] O jogo encerrou com erro (codigo %errorlevel%).
    echo [GT3] Log de crash salvo em: %~dp0logs\ultimo_crash.log
    pause
)

endlocal
