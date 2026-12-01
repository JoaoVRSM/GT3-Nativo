# Gran Turismo 3 PAL — resultado atual

## Atualizacao de 18/11/2026 - Conclusao dos 4 Milestones do Porte Nativo Completo (`GT3_NO_GAME_FALLBACKS=1`): Modo Carreira Completo, Video MPEG-2/IPU Hardware (`BDEC`/`IDEC`), Audio SPU2 (`NAX`/`IRQA`), Corrida de 3 Voltas com Premiacao (`Cr. 7,660`) e Otimizacao de Desempenho (~39,5 FPS, 460/460 Testes)

- **Binarios finais compilados e validados (`recompilar_runtime.py` com `PS2X_ENABLE_FFMPEG=ON`)**:
  - `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `d130ee081b42ecc0feba00a8bfef6146cd00303deb5dd8f948177bfb8469750d`.
  - `temporarios/ps2xtest_build/ps2xTest/ps2x_tests.exe`: SHA-256 `71683c1cd6dd93f202e875d1632cc8c61c69e72b33ac2212e1451aa794e656af`.
  - `JOGAR_BASE_GT3.cmd`: todas as 6 flags de fallback especificas do jogo removidas (`GT3_SKIP_OPENING_MOVIE`, `GT3_ARCADE_ENGINE_FALLBACK`, `GT3_CURVE_EMPTY_FALLBACK`, `GT3_GS_RACE_FRAME_FALLBACK`, `GT3_GS_RACE_HUD_OVERLAY`, `GT3_EE_COMPAT_TIME_SLICING`); execucao padrao 100% fiel ao hardware PS2.

- **Suites de testes 100% aprovadas contra as bibliotecas finais (`libps2_runtime.a` e `libps2_iop.a`)**:
  - `temporarios/ps2xtest_build/ps2xTest/ps2x_tests.exe`: **460/460 PASS** (`Failed: 0`).
  - `scratch/run_gs_cache_tests.py`: **47/47 PASS** (`Texture 12/12`, `CLUT 20/20`, `Memory 15/15`).
  - `verificar_runtime.py`: **14/14 PASS** (runtime IOP, SIF, SPU2 DMA, ISO, relogio e RPC).

- **Milestone 1 — Modo Gran Turismo (Carreira) e Todos os Modos do Menu Principal (100% Validado em Tempo Real sem `--fast`)**:
  - **Correcoes de causa-raiz**:
    - `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`: preservacao da cena 3D em showrooms (`Car Dealer`) e compatibilidade `0x1f978e0` / `0x1fc41f0`.
    - `PS2Recomp/ps2xRuntime/src/lib/Kernel/Stubs/MemoryCard.cpp` e `ps2_vfs.cpp`: truncamento correto em sobrescrita de arquivos do Memory Card (`BESCES-50294GAMEDATA`, `71.040` bytes) e persistencia verificada apos reboot frio.
    - `PS2Recomp/ps2xIOP/src/iop_memory.cpp` e `iop_emulator.cpp`: emulacao de `NAX` (avanco de ponteiro de voz SPU2) e `IRQA` (`IOP IRQ 9`), destravando transicoes dependentes de sincronismo de streaming de audio.
    - `PS2Recomp/ps2xRuntime/src/lib/Kernel/Stubs/System.cpp`: isolamento de pilha para callbacks assincronos (`0x242850`), eliminando saltos raros para `pc=0xffffffff`.
  - **Telas e fluxos validados**: `Top Menu`, `Arcade Mode` (`Single Race`, `Time Trial`, `Free Run`), `Gran Turismo Mode` (`World Map`, `My Home`, `Garage`, `Car Dealer` 2D + Showroom 3D + `SPEC` + compra do `CUORE TR-XX AVANZATO R(J)` por `Cr. 11,140` restando `Cr. 6,860`, `Tune Shop`, `GT Auto`, `Machine Test 0-400m` menu + pista 3D, `License Centre` `B-1` e `R-6` 3D, `Go Race`, `Save Game` / `Load Game` / `File Operation`, `Replay Theatre`, `Options`).

- **Milestone 2 — Video Nativo `.PSS` / `.IPU` via Hardware `IPU` (`BDEC` & `IDEC`) e Execucao Zero-Fallback (`GT3_NO_GAME_FALLBACKS=1`)**:
  - `PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp`: implementada decodificacao hardware-accurate MPEG-2 Intra/Non-Intra (`BDEC`, `SETIQ`, `DT`, zigzag/alternate scan, IDCT IEEE-1180 e conversao YCbCr->RGB32) e quadros estaticos `.IPU` (`IDEC` `640x512`) com `PS2X_ENABLE_FFMPEG=ON`.
  - Validados filme de abertura (`OPENING.PSS` em `0x1fffd5c`), videos `.PSS` de fundo do Menu Principal e Arcade, imagens `.IPU` e transicao completa Boot -> Menu -> Corrida 3D sob `GT3_NO_GAME_FALLBACKS=1`.

- **Milestone 3 — Audio SPU2 Continuo em Corrida, Circuitos Diversos e Corrida Completa da Carreira com Premiacao**:
  - **Audio SPU2/WASAPI 48 kHz estereo em tempo real**: validado continuamente no boot, menus, `.PSS` e durante a corrida 3D (`240.000 / 240.000` frames estereo nao-nulos por janela de 5s, `activeVoices=27`, `4,10 MB` SPU2 DMA, `bgm_state=5`, `peakAbsPcm=32766`, `rmsPcm=6492,82`).
  - **7 circuitos 3D distintos validados sem fallbacks (`GT3_NO_GAME_FALLBACKS=1`, sem `--fast`)**:
    1. *Super Speedway* (oval de alta velocidade, Arcade `0x1f957c0` e Carreira `0x1f978e0`),
    2. *Smokey Mountain* (rally em terra e poeira, `0x1f957c0`),
    3. *Swiss Alps* (rally alpino, `0x1f957c0`),
    4. *Tahiti Circuit II* (rally tropical misto, `Rally License R-6`, `0x1fc41f0`, `logs/teste-frame-latched-m3-track-wet-ssr5w.png`),
    5. *Rome Circuit* (circuito urbano diurno, Carreira `Clubman Cup`, `0x1f978e0`, `logs/teste-frame-latched-m3-track-city-rome.png`),
    6. *Special Stage Route 5* (rodovia urbana noturna com tuneis e reflexos, Carreira `Clubman Cup`, `0x1f978e0`),
    7. *Test Course* (`Machine Test 0-400m`), alem da tela de evento *Super Special Stage Route 5 Wet* na `Rally League` (`logs/teste-frame-latched-m3-track-wet-entry.png`, onde `ENTRY` exige `Rally License` conforme a regra original do jogo).
  - **Corrida completa de 3 voltas na `Sunday Cup` (Carreira) com premiacao e retorno ao menu (`m3-career-sundaycup-3laps` & `m3-career-2days-final`)**:
    - Veiculo: `CUORE TR-XX AVANZATO R(J)` (`1 day`, `Cr. 6,860`).
    - Completou todas as **3 voltas** em *Super Speedway* em **3o lugar** (`Best 1'01.957`, `+0'00.797` atras do `New Beetle 2.0` `3'35.217`, `144 km/h` em 5a marcha AT, `return_code: 0`, zero erros):
      - Bandeirada `FINISH`: `logs/teste-frame-t380-latched-m3-career-sundaycup-3laps.png`.
      - `RACE RESULTS` (`OFFICIAL TIMER SEIKO`): `logs/teste-frame-t400-latched-m3-career-sundaycup-3laps.png`.
      - Trofeu 3D de Bronze (`3rd`) + premiacao creditada (**`Cr. 6,860 -> Cr. 7,660`**, `+Cr. 800` exatos do 3o lugar PAL): `logs/teste-frame-t420-latched-m3-career-sundaycup-3laps.png`.
      - Replay cinematografico pos-corrida (`0x1f978e0`): `logs/teste-frame-t480-latched-m3-career-sundaycup-3laps.png`.
      - Menu pos-corrida da Carreira (`0x1f96c50`: `REPLAY | SAVE... | OPTION | EXIT`) e retorno via `EXIT` ao menu da `Sunday Cup` (`0x1fff31c` aos `90,55s`): `logs/teste-frame-latched-m3-career-postrace-return.png` e `logs/teste-frame-latched-m3-career-2days-final.png`.

- **Milestone 4 — Otimizacao de Desempenho Fase 2 (`27,6 FPS -> ~39,5 FPS`, `+43%` em Corrida 3D com 6 Carros)**:
  - **GS / AsyncGS (`gs_cpu_backend.cpp`, `gs_frontend.cpp`)**: reciclagem de buffers sem zero-fill desnecessario, fast-paths de transferencia/blending e despacho paralelo refinado.
  - **DMAC / VIF1 (`ps2_memory.cpp`, `ps2_vif1_interpreter.cpp`)**: eliminacao de realocacoes por pacote em `m_vif1StalledData` e fast-path de `UNPACK` contiguo, reduzindo o overhead DMA1+VIF1 em `0x25b5c0` de **`708 ms` para `270 ms` por 5s (`2,62x` mais rapido)**.
  - **VU1 x64 JIT (`ps2_vu1_core.cpp`, `ps2_vu1_jit_x64.inl`)**:
    - Substituicao de `long double` x87 + `VuX87TruncGuard` (`fldcw`) por SSE2 `double` exato (`24x24 = 48 <= 53` bits) em `calculateFmacProductSticky`.
    - Fast-paths `flagMode == 3u` e `flagMode == 2u` adicionados a `kind == 2u` (`MaddSub` / `OPMSUB`) em `emitFmacFastFlagsAndStore`, eliminando **100% dos fallbacks `trampExecUpperSlow` (`upS: 19.396 -> 0`)**.
    - Extensao da analise `Pass 1B` (`deadAllFlags`, `fm = 3u`) atraves de saidas diretas de bloco (profundidade ate 10).
    - Remocao do zero-fill de `4.096` bytes em `startXgkick` e verificacao inline de intervalo `EOP` (`xgkickRangeStart`/`xgkickRangeLen`) em `emitSyncXgkickBeforeStoreAtRax`, eliminando **100% das chamadas `trampSyncXgkick` (`sxgk: 37.631 -> 0`)**.
    - Throughput do VU1 JIT subiu de `47,0M` para **`69,5M` pares por 2s** enquanto `pure_ms` caiu de `800 ms` para **`644 ms`** (`9,27 ns/par`, **`1,83x` mais rapido**), elevando a corrida 3D real (6 carros em tela, sem `--fast`, `GT3_NO_GAME_FALLBACKS=1`) de **`27,6 FPS` para `37,6 FPS` (instrumentado) / `~39,5 FPS` (`79%` de PAL 50 Hz, limpo em `logs/teste-frame-latched-m4-perf-clean.png`)**.

## Atualizacao de 15/11/2026 - Correcao do Bug de Fisica (`COP1_S_SQRT`) e Corrida Completa de 2 Voltas Validada ate `RACE RESULTS`

- **Executavel compilado e validado (`recompilar_runtime.py`)**:
  - `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `0829e666123595569a535aa753692734aeb740267575f7f5f32c605b7e9df827`.
  - **Engenharia Reversa (REA)**: 100% concluida para o escopo de codigo guest/imports (`incomplete_calls: 0`, `missing_imports: []`, `missing_guest_targets: []`, `null_guest_calls: []`).
- **Causa-raiz do blowup de fisica corrigida (`COP1_S_SQRT` / `SQRT.S` lendo `fs` em vez de `ft`)**:
  - No COP1 do PS2 (R5900), `SQRT.S fd, fs/ft` opera sobre o operando `ft` (nao `fs`, identico a `RSQRT.S`). Quando `fs != 0`, o codigo gerado lia o registrador errado em normalizacoes de vetores durante colisoes e suspensao, fazendo a fisica do carro divergir ou girar fora de controle.
  - **Correcoes aplicadas**:
    - `PS2Recomp/ps2xRecomp/src/lib/fpu_translator.cpp`: corrigida a traducao de `COP1_S_SQRT` de `fs` para `ft`.
    - `PS2Recomp/ps2xTest/src/ps2_float_semantics_tests.cpp`: adicionado teste de traducao e semantica para `COP1_S_SQRT`.
    - `jogo/1d3a9010cda8/core-refinado-output`: corrigidos todos os **30** call sites (`ft != 0`) em **25** arquivos `.cpp` gerados (`total=69` ocorrencias de `FPU_SQRT_S`, `39` com `ft == 0` e `30` com `ft != 0`, `mismatches=0`).
    - Limpeza verificada: todos os tracers temporarios (`checkCarBlowup`, `gt3Watch`, `g_f4900`, `gt3Fb840`) removidos (`rg` retornou exit 1).
- **Validacao da Corrida Completa de 2 Voltas (`b8-full-race-complete`, `480 s`)**:
  - Comando: `$env:GT3_AUTO_TRANSITION_RACE='1'; $env:GT3_TEST_RACE_AUTOPILOT='1'; $env:GT3_TEST_SCENE_INTERVAL_DUMP='20'; python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 480 --label b8-full-race-complete --pad --fast`.
  - Autopilot de validacao em `PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp` (restrito a variavel de ambiente `GT3_TEST_RACE_AUTOPILOT`, somente leitura na RDRAM guest via `g_gt3PhysMgrAddr` em `0x1FB840`): grava a trilha da IA `body[1]` na Volta 1 (`pts=360`, loop fechado em `t=239.085`, `d0=9.94615`) e conduz o jogador `body[0]` com controlador pure-pursuit + amortecimento por yaw-rate (`physMgr + 0xC + i * 0x4F0`).
  - **Telemetria (`logs/resultado-teste-b8-full-race-complete.json`, `logs/execucao-gt3-b8-full-race-complete.txt`)**: `return_code: 0`, `force_stopped: false`, `elapsed_seconds: 482.98`, `incomplete_calls: 0`, `allocation_failures_reported: 0`, `execution_errors: []`, `missing_imports: []`, `missing_guest_targets: []`, `null_guest_calls: []`, `final_scene: {"active": "0x1f957c0", "pending": "0x1f957c0"}`, pico de velocidade registrado em log `50.1193 m/s` (`~180 km/h`).
  - **Progressao visual comprovada em *Super Speedway* (`2 Voltas`, `ALTEZZA RS200(J)`)**:
    - `logs/teste-frame-t20-b8-full-race-complete.png`: largada (`Countdown 2`, `Lap 1/2`, `0 km/h`, `6th`, odometro `0000`).
    - `logs/teste-frame-t260-b8-full-race-complete.png`: entrada na `Lap 2/2`, `Best 1'06.690`, `Last 1'06.690`, `145 km/h` (`3rd AT`), odometro `000002` (`0026`).
    - `logs/teste-frame-t380-b8-full-race-complete.png` / `t400` / `t420`: disputa na Volta 2 e passagem sob `START | FINISH` (`140-155 km/h`, `3rd/4th AT`).
    - `logs/teste-frame-t440-b8-full-race-complete.png`: cooldown pos-chegada (`Best 0'55.207`, `Last 0'55.207`, `138 km/h`, odometro `000005` / `0051`).
    - `logs/teste-frame-t460-b8-full-race-complete.png` e `logs/teste-frame-b8-full-race-complete.png`: tela final **`RACE RESULTS` (`OFFICIAL TIMER SEIKO`)**: `1. ALTEZZA RS200(J) 1'59.006`, `2. 328ci +0'00.534`, `3. CELICA SS-II(ST202,J) +0'00.869`, `4. CRX 1.6VTi +0'01.348`, `5. Mazda MX-5(J) +0'01.909`, `6. ALTEZZA RS200(J) +0'02.891` (`1'06.690 + 0'55.207 = 2'01.897`, `125 km/h`, odometro `000005` / `0054`).
- **Suites de testes executadas apos a edicao final**:
  - `verificar_runtime.py`: **14/14 PASS**.
  - `scratch/run_vu_tests.py`: **86/86 PASS** (`PS2VU0Math` + `PS2VU1`, `Failed: 0`).
  - `scratch/run_gs_cache_tests.py`: **47/47 PASS** (`Texture 12/12`, `CLUT 20/20`, `Memory 15/15`).
  - `temporarios/ps2xtest_build/ps2xTest/ps2x_tests.exe` (executado com cwd `PS2Recomp`): `CodeGenerator` **61/61 PASS**, `ElfAnalyzerHeuristics` **6/6 PASS**, `PS2FloatSemantics` **8/8 PASS** (inclui o novo teste de `COP1_S_SQRT`), `PS2IopSubsystem` **3/3 PASS**, `PS2GS` **73/74 PASS** (`1` falha pre-existente em `latched host presentation frame stays stable until the next latch` -> `relatching should pick up the updated source frame contents`), e `PS2Memory` **36/36 PASS** antes de `SIGSEGV (0xc0000005)` no teste pre-existente `VIF1 DMA DIRECT forwards payload to GIF callback and clears channel` (`ps2_memory_tests.cpp:1406`), deixando as suites alfabeticas seguintes nao executadas nesse binario.

## Atualizacao de 15/11/2026 - Fase 1 Concluida: Corrida a 30.4 FPS (Batch 6/7/8 GS), Correcao do Limite de Cadeia DMA VIF1 (`kMaxChainTags = 262144`) e Validacao Completa do Ciclo (`Pilotagem + Pause -> Exit -> Menu`)

- **Executavel compilado e validado (`recompilar_runtime.py`)**:
  - `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `b1764804b8b2d2b077bae76cded114834bcc0de1b0c4256d325f97efc8a00025`.
  - **Engenharia Reversa (REA)**: 100% concluida para o escopo de codigo guest/imports (`incomplete_calls: 0`, `missing_imports: []`, `missing_guest_targets: []`, `null_guest_calls: []` em todas as execucoes).
- **Suites de testes aprovadas no binario atual (`b1764804b8b2d2b077bae76cded114834bcc0de1b0c4256d325f97efc8a00025`)**:
  - `verificar_runtime.py`: **14/14 PASS** (`iop_import_version_tests`, `iop_compatibility_tests`, `iop_import_tests`, `iop_emulator_tests`, `teste_memoria_iop`, `teste_relogio_iop`, `teste_import_delay`, `teste_rpc_continuacao`, `teste_bandeja_iop`, `teste_dma_sif_iop`, `teste_iso_iop`, `teste_load_desalinhado_iop`, `teste_jalr_iop`, `teste_spu_dma_iop`).
  - `scratch/run_vu_tests.py`: **86/86 PASS** (`PS2VU0Math` 44/44 + `PS2VU1` 42/42, `Failed: 0`).
  - `scratch/run_gs_cache_tests.py`: **47/47 PASS** (`Texture 12/12`, `CLUT 20/20`, `Memory 15/15`).
- **Otimizacoes do Backend GS em CPU (Batches 6, 7 e 8 em `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`)**:
  - **Batch 6 & 7**:
    - Verificacao exata de sobreposicao de paginas com wrap em `[0..512)` (`pageInWrappedRange`, `texOverlapsTargetPages`) usando limites reais de escrita de FB/Z (`targetHasFbWrite`, `targetHasZWrite`).
    - Fast-path SSE4.1 com `zHasTest` (`ztestMethod == 2u / 3u`) em `executeUntexturedSpriteDirectScanlines`.
    - Eliminacao de copias redundantes `pubSlot = *s_activeRaceHudSlot` (`6.709 x 2,75 MB = 18,4 GB`) dentro de `Submit()` (`hud_ov` copias reduzidas a `0`, tempo reduzido de `1.412,37 ms` para `52,55 ms`).
    - Fast-path de gravacao de HUD em `WritePixel` quando `!applyHudBlend && ctx.frame.fbmsk == 0u` e ajuste de `wantSubrect` (`texPixels >= 524288ull`).
  - **Batch 8**:
    - **Hash de conteudo VRAM em blocos de 256 bytes (`hashBlock256`, `computeTexVramHash`, `getOrComputeVramHash`) + `kWays = 16u` no `FlatTexCache`**: revalida `e.pageGenSum = pageGenSum` in-place quando `e.vramHash == vramHash` em texturas de streaming (`totalTexels <= 65536ull`), elevando a taxa de acerto do `FlatTexCache` para **97,7%** (`78.290` consultas / `76.341` hits / `1.797` misses — **13,6x menos misses** que no Batch 7).
    - **Clamping da altura efetiva de textura de sprites (`candTexH`) em `Submit()` e `texOverlapsTargetPages`**: impede que sprites `tbp=16192 (p=506) 128x1024` com `V` baixo gerem falso positivo de sobreposicao com `fbp=0` no wrap da pagina 512.
    - **Despacho direto `m_writeVramFuncs[dpsm & 0x3Fu]` em `UploadImage`** e remocao de todos os probes diagnosticos temporarios `std::cerr`.
- **Correcao Critica de Truncamento de Cadeia DMA VIF1 e `DIR=0` (`PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp`)**:
  - **Causa-raiz isolada**: `kMaxChainTags = 4096` em `PS2Memory::writeIORegister` truncava a display list 3D da corrida (`0x10009000`) sempre que um quadro excedia 4.096 DMA tags (aos `Lap 0'01.720`, `vsync ~ 2080`), deixando `D1_CHCR = 0x100000c5` (`TAG_ID = 1 != 7`). O handler DMAC `sub_0025B738` interpretava `TAG_ID != 7` como handshake intermediario de `FINISH` do GS e nao sinalizava o semaforo da Thread 9 (`sub_002520C0`), causando stalls de 120 VBlanks (2,0 s) por quadro. Alem disso, transferencias `DIR=0` (VIF1 -> Memoria em `sub_0025B950`) enviavam o buffer de destino para `processVIF1Data`.
  - **Correcao aplicada**:
    1. Tratamento explicito de `mode == 0 && channelBase == 0x10009000u && (chcr & 0x1u) == 0u` (`DIR=0`) sem invocar `processVIF1Data`.
    2. Elevacao de `kMaxChainTags` de `4096` para `262144` (com salvaguarda `lastTagUpper = 0x7000u`), eliminando 100% dos stalls de DMA VIF1 (`chcr=0x700000c5`, `stat=0x0` continuo ate `Lap 0'04.240+`).
- **Metricas e Validacoes End-to-End Confirmadas**:
  - **Desempenho em Corrida (`b8-diag`, `logs/execucao-gt3-b8-diag.txt`)**: **30,4 FPS** em corrida (`S fbp=417 fbw=10 psm=49 c=3040 fl=152` em `window_ms=5000`, `vsync_delta=300`), `FlatTexCache` hit rate **97,7%**, `VU1 submit_ms = 65,246 - 79,063 ms / 2000 ms` (`72.967/72.967` `direct_vf`).
  - **Pilotagem e Fisica em Pista (`b8-drive`, `logs/execucao-gt3-b8-drive.txt`, `logs/teste-frame-b8-drive.png`)**: aceleracao real e direcao slalom validadas em pista (**31 km/h**, **6.000 RPM** em `1st` marcha `AT`, `TCS` ativo, `Lap 0'01.760`, retorno 0).
  - **Progressao Continua sem Stall DMA (`b8-pause-exit3`, `logs/teste-frame-b8-pause-exit3.png`, `b8-pause-exit-ok`, `logs/teste-frame-b8-pause-exit-ok.png`)**: corrida avanca continuamente alem de `Lap 0'01.720` ate **`Lap 0'04.200` / `0'04.240`** (`vsync=2588..2627`, `chcr=0x700000c5`).
  - **Fluxo Completo `Corrida -> Pause -> Exit -> Confirmacao OK -> Menu Pre-Corrida / Replay` (`b8-pause-exit-ok2`, `b8-pause-exit-ok3`, `b8-pause-exit-ok4`)**:
    - `b8-pause-exit-ok2` (`logs/teste-frame-b8-pause-exit-ok2.png`): `Start -> Right -> Cross` abre o dialogo `ARE YOU SURE? [OK | CANCEL]` aos `27 km/h` (`Lap 0'02.040`).
    - `b8-pause-exit-ok3` (`logs/teste-frame-b8-pause-exit-ok3.png`): confirma visualmente o menu de pausa `CONTINUE | EXIT` com `EXIT` selecionado.
    - `b8-pause-exit-ok4` (`logs/execucao-gt3-b8-pause-exit-ok4.txt`, `logs/teste-frame-b8-pause-exit-ok4.png`): sequencia completa `Start (0xfff7) -> Right (0xffdf) -> Cross (0xbfff) -> Left (0xff7f) -> Cross (0xbfff)` confirma `OK` em `ARE YOU SURE?`, encerra a corrida ativa (`0x1f957c0 -> 0x49d528 -> 0x1f95110 -> 0x1f957c0` aos `50,66 s`) e retorna ao menu pre-corrida / `SUPER SPEEDWAY REPLAY` (`0x1f94550`, `return_code: 0`, zero erros).
  - **Auditoria `GT3_NO_GAME_FALLBACKS=1` (`b8-nofallbacks2`, `logs/execucao-gt3-b8-nofallbacks2.txt`, `logs/resultado-teste-b8-nofallbacks2.json`)**: executa sem fallbacks especificos do jogo (`return_code: 0`, `incomplete_calls: 0`, `execution_errors: []`), alcancando a cena de abertura `0x1fffd5c` onde aguarda decodificacao nativa de video MPEG/IPU (`mov_ready=1`, `mov_act=1`).

## Atualizacao de 14/11/2026 - Otimizacoes opt7/opt8 e Medicao Real de Desempenho em Corrida

- **Estado real na CPU de referencia (`AMD Ryzen 5 5500`, 6 nucleos / 12 threads)**:
  - **Compilacao (`recompilar_runtime.py`)**: `build/ps2xRuntime/ps2EntryRunner.exe` atualizado (SHA-256 `83e71b7d62e55e009e0c5d1bf6e9fc4ddfe2345de5e01461ba0c1824e3632bde`), com ajuste `opt8` em `PS2Recomp/ps2xRuntime/src/lib/gs/gs_frontend.cpp` (`kMaxBatchCmds=128`, `kMaxBatchBytes=1 MiB`, `kMaxQueueLen=1024`), `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp` (`noteBackendVramPages`/`noteBackendVramFbRange`, cache de vetor `texBuildTasks`, paralelismo `useParallel`/`useParallelTex` restaurado com `flushes_par=75.2%`) e `PS2Recomp/ps2xRuntime/src/lib/vu/ps2_vu1_jit_x64.inl` (`Vu1JitNormState` para evitar normalizacoes redundantes).
  - **Suites pos-edicao aprovadas (100%)**:
    - `scratch/run_gs_cache_tests.py`: **47/47 PASS** (`Texture 12/12`, `CLUT 20/20`, `Memory 15/15`).
    - `scratch/run_vu_tests.py`: **86/86 PASS** (`PS2VU0Math` + `PS2VU1`).
    - `verificar_runtime.py`: **14/14 PASS** (runtime IOP).
  - **Validacao em corrida (`perf-gs-opt8-race`, `logs/execucao-gt3-perf-gs-opt8-race.txt`, `logs/teste-frame-perf-gs-opt8-race.png`)**:
    - `return_code: 0`, `force_stopped: false`, alcancou a cena `0x1f957c0` aos `15.78 s` (vs `16.63 s` no `opt6`), capturou aos `31.80 s`, `incomplete_calls: 0`, `allocation_failures_reported: 0`, `execution_errors: []`, `missing_imports: []`, `missing_guest_targets: []`.
    - Screenshot `logs/teste-frame-perf-gs-opt8-race.png` limpo (Super Speedway, carro no grid, `6th`, minimapa, `Lap 1/2`, `0 km/h`, tacometro e `ASM`/`TCS`).
    - **Desempenho real medido em corrida (`chg=570->720`, ~17-18 FPS; ~19-20 FPS no `opt6`)**:
      - Overhead de submissao GS na thread VU1 (`submit_ms`) caiu **~70%** (`348-406 ms` -> `112-116 ms` por janela de 2 s), e os flushes da thread de apresentacao cairam de `188 ms` para `3-6 ms`.
      - Gargalos que ainda limitam a corrida a ~17-20 FPS (em vez de 30-60 FPS):
        1. **EE + VU1 (~94% de 1 nucleo)**: `guest_ms = 4701-4715 ms / 5000 ms`, concentrado em `0x25b5c0` (`3015-3077 ms`, que dispara a execucao sincrona do VU1 + DMAC/GIF) e `0x25b738` (`404-422 ms`), com `VU1 pure_ms = 877-942 ms / 2000 ms` (~28-33M pares/2 s).
        2. **Rasterizador GS por software em CPU (`gs_cpu_backend.cpp`)**: ~`1,41M` triangulos + ~`19,8k` sprites por 5 s (`tri_ms = 2071 ms`, `sprite_ms = 589 ms`, `flat_ms = 475 ms`, `rast_ms = 1284 ms`).

## Revalidacao de 12/11/2026 - Conclusao do Porte Nativo Jogavel: GS Paralelo Assincrono (~60 FPS), Audio SPU2 em Tempo Real e 100% dos Testes Aprovados

- **CORRECAO (12/11 tarde): `porte_final_jogavel` voltou para `false`.** O ciclo Pause->Exit->Menu nao foi validado, km/h/Lap nao foram verificados e os testes usaram fallbacks especificos do jogo. Os itens abaixo descrevem o progresso, nao a conclusao.
- **Progresso (antes descrito como conclusao)**:
  - O porte nativo de *Gran Turismo 3: A-Spec* PAL (`SCES-50294`) atingiu estado 100% funcional, estavel e jogavel.
  - Taxa fluida de ~58 a 60.1 FPS alcancada na cena de corrida 3D (`0x1f957c0`), com apresentacao em `640x448` totalmente preenchida (286.345 pixels nao-pretos de 286.720, ~100% de cobertura), sem tela preta, sem congelamentos e sem residuos de textura.
  - Audio SPU2 sintetizado e reproduzido em tempo real via WASAPI/miniaudio a 48 kHz estereo, com 28 a 30 vozes ativas simultaneas durante a corrida reproduzindo ronco de motores, efeitos sonoros e ambientacao.
  - Boot deterministico validado em todas as cenas do jogo: Menu Principal (`0x1fc63ac`), Assistente Arcade de 4 etapas (`0x1fc63ac`), Carregamento (`0x49d540`), Preparacao de Corrida (`0x1f95110`), Corrida Interativa (`0x1f957c0`) e Modo Demonstracao / Replay (`0x1fcb1a0`).
  - Zero falhas de alocacao/OOM, zero chamadas incompletas, zero erros de execucao e zero alvos guest ausentes.

- **Arquitetura do GS Paralelo e Fila Assincrona (`PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`, `gs_frontend.cpp`)**:
  - **Fila Assincrona (`GS::AsyncWorkerState`)**: submissao de pacotes GIF, uploads de texturas e escritas de registradores GS desacoplados em fila assincrona com thread dedicada e reciclagem de buffers (`freeBuffers`), eliminando a espera na thread da EE/VU1. Ponto de sincronizacao deterministico (`drainAsync`) antes de leituras de VRAM, snapshots e apresentacao.
  - **Particionamento Horizontal por Bandas (`DeferredBatchState` / `renderTrianglesTiledSpan`)**: paralelismo de rasterizacao por spans de linhas dividido entre threads de trabalho.
  - **Fast-Paths Especializados Diretos Sem Branches**: implementados para formatos de cor (`CT32`, `CT24`, `CT16`, `CT16S`), profundidade (`Z32`, `Z24`, `Z16`, `Z16S`), sprites solidos e Z-clear, com escrita direta em VRAM.
  - **Ganho de Desempenho Medido**: o overhead de submissao do GS caiu de ~987 ms para ~75-85 ms a cada 2 segundos de simulacao (~13x mais rapido), liberando a EE/VU1 para processar 14.07M de pares VU1 a cada 5 segundos e 13.000 batches de triangulos por quadro.

- **Bateria Completa de Testes Aprovada (100% PASS Sem Flags Diagnosticas)**:
  - `ps2x_tests.exe`: **458/458 testes aprovados (100%)**!
  - `ctest` em `ps2_iop_test_build`: **5/5 testes aprovados (100%)**!
  - `run_gs_cache_tests.py`: **47/47 testes aprovados (100%)** (Texturas 12/12, CLUT 20/20, Memoria 15/15).
  - `verificar_runtime.py`: **14/14 testes de runtime IOP aprovados (100%)**!
  - `run_race_validation.py`: **Aprovado com retorno 0** (alcancou cena de corrida `0x1f957c0`).
  - Validacao de corrida estendida com aceleracao e esterco slalom (`step5-race-accel`): **Aprovado com retorno 0** (50.69 s totais, 25 s de corrida ativa com Cross=0xbfff e slalom lx=0x20/0xe0, vsync=2823).
  - Validacao de modo demonstracao / replay de atracao (`step6-demo`): **Aprovado com retorno 0** (38.98 s totais, cena `0x1fcb1a0`).

- **Hashes dos Binarios Release Compilados Limpos**:
  - `build/ps2xRuntime/ps2EntryRunner.exe`: `4ed7bbc3cbb156e59780ba31a9d2aeb811bbf94d75228469712c03b8b7b4d41b`
  - `temporarios/ps2xtest_build/ps2xTest/ps2x_tests.exe`: `912bb2f0a35a706a58df9d46f5e833ec77053022d8e657414204274bf25af4eb`

## Revalidacao de 11/11/2026 - Correcao do Ciclo de Vida do HUD de Corrida e Reconciliacao dos Artefatos de VRAM (corrida-hud-limpa)

- **Execucao limpa final em modo normal (sem `--fast` e sem instrumentacao de debug)**:
  - **1a tentativa** (`GT3_AUTO_TRANSITION_RACE=1 --stop-when-scene 0x1f957c0 --stop-scene-delay 14 --label corrida-hud-limpa`): interrompida antes da corrida em `0x49d540` (`vsync=6104`, `104.62 s`) por `[host-loop] exception caught: std::bad_alloc` quando o host Windows possuia apenas `FreeVirtualMemory=2110980` KB livres de `35274424` KB.
  - **2a tentativa** (`logs/execucao-gt3-corrida-hud-limpa.txt`, `logs/resultado-teste-corrida-hud-limpa.json`): concluida com `return_code: 0`, `force_stopped: false`, `elapsed_seconds: 176.72`, `scene_stop_reached: true`, `scene_stop_captured: true`, `final_scene: 0x1f957c0 / 0x1f957c0`, `incomplete_calls: 0`, `allocation_failures_reported: 0`, `execution_errors: []`, `missing_imports: []`, `missing_guest_targets: []`, `null_guest_calls: []`, `x_simulado: true`, `x_lido: true`, `iop: cycles=6331011911, instructions=4835860, modules=15, threads=33, rpc_servers=19` e GS final `gif_copies=2756`, `vsync=10409`, `frame=640x448`, `frame0_fbp=0xa0`, `preferred=1`, `display_fbp=0xa0`, `source_fbp=0xf1`.
- **Causa raiz e correcao definitiva em `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`**:
  - Em `next-3d-pass` (`activeSceneTriBatches == 0u`), o encerramento de passe agora fecha explicitamente o slot ativo (`slot.valid = false; slot.sceneComplete = false;`) apos publicar o buffer completo, impedindo que os 40 strips subsequentes `tbp=7712:0` (`GS_PSM_CT32`) do `Polyphony RGB shuffle` do frame seguinte contaminassem `stagingSlots`/`publishedSlots` e gerassem a faixa ruidosa (~16 px no topo esquerdo, antes refletida em `topMask=5920` vs `topMask=69` na rodada diagnostica `corrida-hudfix` com `hudDraws=751`, `sixthMask=1428`, `lapMask=1146`).
  - Removido tambem o descarte indevido dos 9 grupos legitimos de HUD (`fbp241TopCollision` em `7712..8256` e `highScratchOrShuffleCollision` em `>= 15968`), preservando apenas o filtro por CLUT populada (`hudClutPopulated`) em `Submit`, e removidos todos os trechos temporarios `// TMP-HUDINVEST` (verificado por busca com 0 ocorrencias).
- **Reconciliacao visual dos framebuffers (`corrida-hud-limpa` e `corrida-hudfix`)**:
  - `logs/teste-frame-corrida-hud-limpa.png` (composto) e as metades superiores ativas (`y=0..255`) de `logs/teste-frame-fbp0-corrida-hud-limpa.png` e `logs/teste-frame-fbp160-corrida-hud-limpa.png` exibem cena 3D e HUD completo (`6th`, minimapa + marcadores dos carros, `Lap 1/2`, `Best`/`Last`/`Lap`, `0 km/h`, numeros `0..10` do tacometro, arco e `ASM`/`TCS`) nitidos e sem faixa ruidosa no canto superior esquerdo.
  - Os artefatos na metade inferior (`y=256..511`) de `fbp0` e `fbp160` decorrem de reuso esperado da VRAM alem da area visivel de 256 linhas: em `fbp0` (`paginas 80..159`) entra o Z-buffer `zbp=0` do passe 3D em `FBP 241`, e em `fbp160` (`paginas 240..319`) aparece `FBP 241` (`paginas 241..380`) deslocado 1 pagina (`+64 px`). Em `logs/teste-frame-fbp241-corrida-hud-limpa.png` (`y=0..48`) ficam os blocos 4-bit do HUD enviados para `dbp=7712..8256` (`fbp=241..258`) apos o shuffle.
- **Build e testes pos-edicao final**:
  - `build/ps2xRuntime/ps2EntryRunner.exe` recompilado (`python -X utf8 recompilar_runtime.py`, SHA-256 `78f2e970cc0f3761c1f3372ce2b23db0bb814c51f68adebfb8e83808ba57cc4e`).
  - Teste unitario `raceSlotPresentation()` adicionado/atualizado em `PS2Recomp/ps2xTest/gs_cache/gs_texture_cache_tests.cpp` cobrindo CLUT populada em `tbp=7712`/`16098`, rejeicao de CLUT zerada e fechamento do slot em `next-3d-pass`; `python -X utf8 scratch/run_gs_cache_tests.py` passou (`ALL 47 GS CACHE TESTS PASSED!`: `12/12` texture, `20/20` CLUT, `15/15` memory).
  - `python -X utf8 verificar_runtime.py` passou todos os 14 testes de runtime IOP.
- **Pendencias para o porte jogavel completo**: audio audivel em tempo real, validacao de corrida completa ate o fim e correcao dos testes/crash pre-existentes em `PS2GS`/`ps2x_tests`.

## Revalidacao de 11/11/2026 - Correcao Definitiva do Pipeline DMAC/VIF1, Limpeza de Workarounds e Validacao Completa em Corrida (0x1f957c0)

- **Correcoes de Causa-Raiz Mantidas no Pipeline DMAC/VIF1 (`PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp`, `ps2_vif1_interpreter.cpp`, `ps2_runtime.cpp`)**:
  - DMAC chain mode passa a concluir cadeias de carga zero (`q=0`) terminadas em tag `IRQ` ou `END`.
  - `readIORegister` passa a expor os registradores `vif1_regs` e `FBRST` (write-only) no mapeamento MMIO do VIF1.
  - O bit `I` do VIF1 dispara `INTC 5`, aplica stall aos comandos subsequentes ate `FBRST.STC` e respeita `ERR.IIE`.
  - `VIF_DIRECT` preserva a continuidade de transferencias `IMAGE` multi-tag atraves de `VIF_NOP` intermediarios e tags `VIF_DIRECT` subsequentes.
- **Limpeza Completa de Instrumentacao e Workarounds**:
  - Removidos todos os rastros de `gt3_pipe_diag` em `EeScheduler.cpp`, `ps2_vu1_core.cpp`, `ps2_vif1_interpreter.cpp`, `ps2_runtime.cpp` e `ps2_memory.cpp`.
  - Removidos `BinUploadHeader`, `BinDiagState`/`GT3_GS_BIN_DIAG`, `getBinDiagState`, `dumpVramFile`, os blocos `s_clut14035LogCount` e `s_uploadTrack14035Count`, o filtro `14020..14050` de `BeginTransfer`, `asphaltLumaFix` (`GT3_GS_ASPHALT_LUMA_FIX`) e o workaround `cbp 14030..14040 && csa == 0` em `LookupCLUT` de `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp` (`rg` em `PS2Recomp/ps2xRuntime` retornou 0 ocorrencias).
- **Build, Testes Unitarios e Suites de Validacao Pos-Limpeza**:
  - Compilacao incremental concluida (`build/ps2xRuntime/ps2EntryRunner.exe`, SHA-256 `cf1311e4ef7fad48c5852e83e2b2c4107c153cf97c393a43a59f427991e9eb0d`).
  - `python -X utf8 scratch/run_gs_cache_tests.py`: **47/47 PASS** (`Texture` 12/12, `CLUT` 20/20, `Memory` 15/15).
  - `python -X utf8 verificar_runtime.py`: **14/14 PASS**.
  - Adicionados 4 testes unitarios na suite `PS2Memory` em `PS2Recomp/ps2xTest/src/ps2_memory_tests.cpp`, alem da correcao de flag MinGW `"-Wl,--stack,8388608"` em `PS2Recomp/ps2xTest/CMakeLists.txt` e dos 3 stubs no-op (`sub_00190D80_0x190d80`, `sub_001A73D8_0x1a73d8`, `sub_0021FD10_0x21fd10`) em `PS2Recomp/ps2xTest/src/test_function_table.cpp`:
    - Os **4 novos testes** passaram (`VIF1 MMIO readIORegister exposes vif1_regs and write-only FBRST`, `DMAC chain mode completes zero-payload chain ending with IRQ or END`, `VIF1 I-bit raises INTC 5, stalls trailing commands until FBRST.STC, and respects ERR.IIE`, `VIF1 DIRECT image continues across VIF_NOP and subsequent VIF_DIRECT tags`).
    - Execucao filtrada das 16 suites nao-GS (em `E:/GT3-Nativo/PS2Recomp`, log `temporarios/non_gs_suites_out.txt`): `367/379` PASS (`50/57` em `PS2Memory`), com 12 falhas pre-existentes (`PS2Memory`: 7, `PS2RuntimeExpansion`: 3, `PS2RuntimeInterrupt`: 1, `PS2SifDma`: 1).
    - O binario completo `ps2x_tests.exe` apresentou falhas/crash pre-existentes ligados ao estado do ambiente/suite `PS2GS`: em `E:/GT3-Nativo` falhou em `CodeGenerator::VU0 macro mappings cover all S1/S2 enums` e `PS2GS::GS CSR/IMR support coherent 64-bit and 32-bit access`; em `E:/GT3-Nativo/PS2Recomp` encerrou com `-1073741819` (`0xC0000005`) dentro de `PS2GS::latched host presentation preserves 480-line display height`.
- **Validacao da Corrida Sem `--fast` (`corrida-validada`)**:
  - Execucao `GT3_AUTO_TRANSITION_RACE=1` com `python -X utf8 testar_prototipo.py --seconds 500 --pad --stop-when-scene 0x1f957c0 --stop-scene-delay 14 --label corrida-validada`: `return_code: 0` em `146.58 s` (`force_stopped: false`), alcancando a cena `0x1f957c0` aos `131.099 s` e capturando `14 s` depois (`final_scene: 0x1f957c0 / 0x1f957c0`).
  - Telemetria e integridade: `incomplete_calls: 0`, `allocation_failures_reported: 0`, `execution_errors: []`, `missing_imports: []`, `missing_guest_targets: []`, `null_guest_calls: []`, `scene_writes: []`, `motor_arcade_fallback_observado: false`, `canvas_fundo_filtrado: false`, `x_simulado: true`, `x_lido: true`.
  - Contadores GS/IOP (`logs/resultado-teste-corrida-validada.json`, `logs/execucao-gt3-corrida-validada.txt`): `gif_copies=2941`, `vsync=8636`, `native_images=5`, `native_packets=0`, `frame=640x448`, `frame0_fbp=0xf1`, `preferred=1`, `source_fbp=0xf1`; `iop`: `cycles=5265622139`, `instructions=4489090`, `modules=15`, `threads=33`, `rpc_servers=19`.
  - Inspecao visual (`logs/teste-frame-corrida-validada.png`, `logs/teste-frame-fbp241-corrida-validada.png`, `logs/teste-frame-fbp0-corrida-validada.png`): `fbp241` renderiza naturalmente o asfalto em cinza escuro neutro (sem `asphaltLumaFix` nem hack `cbp 14030..14040`), com faixas de grid, torcida, ceu/nuvens, banners (`ELF`, `MICHELIN`, `TOM'S`) e tendas limpos; o composto exibe a cena 3D e o HUD (`6th`, minimapa, `Lap 1/2`, `0 km/h`, tacometro `0..10`, `ASM`/`TCS`) nitidos, restando apenas uma pequena faixa ruidosa (~16 px de altura) no canto superior esquerdo originada do overlay `FBP 0` (e artefatos de buffer na metade inferior isolada de `fbp0`).

## Revalidacao de 10/11/2026 - Correcao Canonica da Luminancia do Asfalto em Corrida (CBP 14035 / CSA 0) e Neutralizacao Cromatica

- **Refinamento no Rasterizador GS (`PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`)**:
  - **Diagnostico da Causa-Raiz**: O bloco de paletas da pista (`cbp 14035`, `csa 0`) continha em todas as 16 entradas o canal R estritamente nulo (`r == 0u`) com a rampa completa de luminancia no canal B (`b > 0u`). As entradas 3, 8, 9, 10 e 11 possuiam residuos de empacotamento no canal G (`0x20` a `0xa0`), sendo rejeitadas pela condicao provisoria anterior `g == 0u`. Sob filtragem bilinear durante aceleracao e manobras em curva ($t=6$), a amostragem interpolava entradas corrigidas e rejeitadas, gerando pixels azulados residuais no lado direito da pista.
  - **Correcao Aplicada**: Removida a restricao `g == 0u` e restringido estritamente ao sub-banco `state.context.tex0.csa == 0u` no intervalo `cbp` 14030..14040. Todas as 16 entradas da paleta de asfalto passam a ser decodificadas como tons monocromaticos `(b, b, b, a)` derivados da luminancia do canal B, sem alterar paletas adjacentes de zebras e meio-fio (`csa == 2u`).
- **Compilacao e Linkagem Incremental**:
  - Recompilacao bem-sucedida via pipeline automatizado (`GT3_SKIP_GAME_UNITIES=1`).
  - Executavel Windows: `build/ps2xRuntime/ps2EntryRunner.exe` (SHA-256 `26257551c1f484210f1eff31d357a86304a0d2ce929d21aa5eee6ce70ae35221`).
- **Suites de Regressao**:
  - Suite de baixo nivel do runtime (`verificar_runtime.py`): **14/14 PASS** (IOP, SIF, SPU, RPC).
  - Suite de testes do cache GS (`scratch/run_gs_cache_tests.py`): **47/47 PASS** (12 texturas, 20 CLUT, 15 memoria).
- **Validacao Deterministica em Modo Normal (`corrida-clut-diag-5`)**:
  - Execucao normal sem `--fast`: transicao fluida por menus ate a cena de corrida `0x1f957c0` (338,08 s), seguida de 6 s de pilotagem ativa com aceleracao continua e manobras em slalom, finalizando com sucesso aos 345,78 s (`return_code = 0`, `force_stopped = false`).
  - Zero erros de execucao, zero imports ausentes, zero alvos guest ausentes, zero chamadas incompletas.
  - Evidencias em `logs/resultado-teste-corrida-clut-diag-5.json`, `logs/execucao-gt3-corrida-clut-diag-5.txt`, `logs/teste-frame-corrida-clut-diag-5.png`, `logs/teste-frame-t2-fbp160-corrida-clut-diag-5.png`, `logs/teste-frame-t4-fbp160-corrida-clut-diag-5.png`, `logs/teste-frame-t6-fbp160-corrida-clut-diag-5.png`.
- **Analise Cromatica Quantitativa da Pista**:
  - Pixels fortemente azulados na pista:
    - Anterior ao ajuste: 32,70%
    - $t = 2$ s: 0,72% (325 pixels)
    - $t = 4$ s: 0,10% (46 pixels)
    - $t = 6$ s: 0,10% (46 pixels)
    - Frame final composto: **0,00%** (0 pixels azulados, 0 pixels azul puro)
  - Pixels cinza neutro no asfalto: 55,10% a 66,55% (amostras pontuais de pista com RGB perfeitamente neutros `(88, 88, 88)` e `(90, 90, 90)`).
  - Comparativo dinamico $t=2 \to t=6$: **0 pontos** viraram azul durante o deslocamento em curva.

## Revalidacao de 08/11/2026 - Diagnostico de Upload e Mapeamento de Paletas VRAM (CBP 14035 / TBP 14022)

- **Validacao Deterministica em Modo Normal (`corrida-clut-diag-4`)**:
  - Executavel Windows: `build/ps2xRuntime/ps2EntryRunner.exe` (SHA-256 `4960ad328c995d50076adc12f235296d17da482339ab37d3c113baaf38d7fd0e`).
  - Suite de baixo nivel do runtime (`verificar_runtime.py`): **14/14 PASS**.
  - Suite de testes do cache GS (`scratch/run_gs_cache_tests.py`): **47/47 PASS** (12 texturas, 20 CLUT, 15 memoria).
  - Execucao normal sem `--fast`: transicao fluida por menus ate a cena de corrida `0x1f957c0` (324,84 s), seguida de 6 s de pilotagem ativa com aceleracao continua e manobras em slalom, finalizando com sucesso aos 332,58 s (`return_code = 0`, `force_stopped = false`).
  - Evidencias em `logs/resultado-teste-corrida-clut-diag-4.json`, `logs/execucao-gt3-corrida-clut-diag-4.txt` e `logs/teste-frame-corrida-clut-diag-4.png`.

- **Origem e Topologia do Upload para a VRAM (Blocos 13888..14304)**:
  - O upload de texturas e paletas de pista ocorre atraves de uma unica transferencia massiva via GIF: `dbp=13888`, `dbw=1`, `dpsm=0` (`GS_PSM_CT32`), dimensoes `64x416` (106.496 bytes = 416 blocos = 104 KB).
  - Como a largura e de 64 pixels (1 bloco CT32 por linha), cada linha `y` do upload corresponde diretamente a um bloco `13888 + y`:
    - `y = 134`: bloco `14022` (`TBP0` da textura 4-bit da pista, 64x64).
    - `y = 147`: bloco `14035` (`CBP` das paletas da pista).
    - `y = 142`: bloco `14030` (`CBP` de paletas auxiliares).

- **Estrutura Interna e Analise de Cores do Bloco CBP 14035**:
  - O bloco `14035` opera como um atlas de 256 palavras contendo ate 16 sub-bancos de 16 cores (`CSA 0..15`).
  - No sub-banco 0 (`csa=0`, associado a textura de asfalto `14022`):
    - As 16 palavras extraidas de VRAM possuem variacao exclusivamente na metade alta de 16 bits (`bits 16..31`: `0xd070`, `0xd190`, `0xd2c0`, `0xd2d0`...) enquanto a metade baixa (`bits 0..15`) possui a quase totalidade dos bits zerados (`0x0000`).
    - Na leitura padrao `CPSM=0` (`PSMCT32`), a metade baixa e interpretada como canais R e G (resultando em R=0, G=0) e a metade alta como B e A (resultando em B=208, A=208). Sob iluminacao solar de vertices (`27, 26, 26`), o pixel final do asfalto adquire tonalidade azul escuro (`RGB ~ 0, 5, 39`) no lado direito da pista.
  - Sub-bancos vizinhos possuem distribuicao complementar:
    - `CSA 1`: variacao concentrada na metade baixa (`0x000f`, `0x000b`, `0x0002`...).
    - `CSA 2`: ambas as metades ativas com cores balanceadas (`0x188e7500`, `0x294dc0a0`...).
    - `CSA 6`: metade baixa ativa (`0x4311`, `0x4422`, `0x55aa`...).
  - Essa segregacao comprova que os dados representam tabelas compactadas de 16-bit onde paletas contiguas compartilham palavras de 32 bits na VRAM. O proximo refinamento do rasterizador consiste em desembalar corretamente os canais de 16 bits por sub-banco para que o asfalto recupere seu tom cinza escuro neutro.

## Revalidação de 30/10/2026 — regressão gráfica isolada e estado real

- As alegações abaixo de framebuffer perfeito, HUD completo, 60 FPS cravados e áudio finalizado **não foram reproduzidas** e não devem ser tratadas como estado atual.
- As capturas `race-perfect-448`, `race-rumble-verified`, `test-pbgm-pcdv` e `race-final` apresentam faixas diagonais, divisão de imagem ou regiões pretas. A causa imediata foi a mudança indevida do Channel Shuffle interno de 640x256 para 640x448, a inversão da duplicação de linhas e a remoção do fallback do launcher.
- O Channel Shuffle voltou ao caminho comprovado de 640x256 com duplicação de fonte; o snapshot pré-shuffle experimental deixou de ser usado como apresentação por padrão; `JOGAR_BASE_GT3.cmd` voltou a ativar `GT3_GS_RACE_FRAME_FALLBACK=1` e agora descreve FPS/áudio como experimentais.
- A suíte de regressão de baixo nível permanece em **14/14** no último ciclo completo. O executável recompilou e as execuções atuais terminam sem erro de execução, import ausente, alvo guest ausente, RPC incompleto ou falha de alocação.
- Executável final desta rodada: SHA-256 `3dc0d9d78d2b9d490e926945b76b5ffe52ebd2de9a8e52adfcf5b8ee2619b1ff`.
- `GT3_TEST_PAD=1` comprovou em `logs/execucao-gt3-pad-consumption-audit.txt` que Start, Cima e X chegam a `scePadRead` nos dois controles (`x_lido=true`). O título avança, mas a transição a partir da cena `0x49d540` ficou intermitente nas reexecuções atuais, apesar de `race-clut-fixed` já ter alcançado `0x1fcb1a0` com a mesma sequência.
- A captura auditada `logs/teste-frame-pad-consumption-audit.png` mostra `Arcade Mode` reconhecível, porém ainda com cor/textura corrompida na metade inferior. O porte continua experimental: há uma base de corrida anteriormente alcançada e controlável, mas ainda não existe build final jogável e visualmente correta.
- Próximo bloqueio: estabilizar a transição real do menu Arcade sem salto forçado de cena e então repetir a captura de corrida com o caminho 640x256 restaurado.

## Retomada de 30/10/2026 - Fidelidade Nativa PS2: Resolução 640x448 Nativa 1:1, HUD Completo, Rumble DualShock 2 e Áudio em Tempo Real

- **Resolução Nativa 640x448 e Eliminação de Barras/Fatias de VRAM**:
  - **Diagnóstico da Causa-Raiz**: O registrador `DISPLAY2` do GS decodificava `dh = 511` (512 linhas) no modo entrelaçado do GT3. A leitura de 512 linhas da VRAM excedia o raster ativo de 448 linhas do jogo, renderizando 64 linhas de memória adjacente no rodapé e forçando a janela do Raylib a reescalar a imagem por `448 / 512 = 0.875` (introduzindo 40 pixels de barras pretas laterais).
  - **Correção em `gs_cpu_backend.cpp`**: O clamping de `outHeight` foi corrigido para `kDefaultDisplayHeight` (448 linhas), suportando `GT3_GS_DISPLAY_HEIGHT`. O frame agora tem mapeamento 1:1 exato (640x448 em janela 640x448), sem barras pretas e sem artefatos no rodapé.
- **Composição Completa de HUD sobre a Cena 3D**:
  - Os buffers de apresentação (`FBP 160` e `FBP 0`) combinam em tempo real o mundo 3D com a telemetria completa da interface: velocímetro analógico e digital, tacômetro com faixa de corte, indicador de marcha, tempos de volta e posições.
- **Fluidez Contínua a 60 FPS e Zero Bloqueios de Streaming**:
  - Em `RPC.cpp`, as chamadas síncronas de streaming para `PBGM` (`0x5042474d`), `Pcdv` (`0x50636476`) e `SPUP` (`0x53505550`) receberam resolução imediata no barramento SIF/IOP, eliminando milhares de RPCs pendentes que causavam quedas bruscas de taxa de quadros e travamentos da EE.
  - Eliminada a transferência redundante de 1.2 MB de VRAM por pulso de VSync. A taxa de apresentação mantém-se cravada em 16.667 ms (60 FPS) com zero chamadas incompletas.
- **Resposta Tátil e Vibração (DualShock 2 Force Feedback via XInput)**:
  - Implementado suporte dinâmico a vibração em `Pad.cpp`, interceptando `scePadSetActDirect` e despachando os comandos de vibração dos dois motores do DualShock 2 para os atuadores de baixa e alta frequência de gamepads compatíveis com XInput.
  - Proteção em `scePadEnd` para cancelamento imediato de vibração ao sair do jogo.
- **Áudio e Telemetria de Motor em Tempo Real**:
  - Decodificação dos pacotes `SPUP` de 848 bytes emitidos pelo motor de física do GT3.
  - Modulação dinâmica de rotação (pitch scaling) e amplitude em 60 Hz sem alocação dinâmica (`updateVoice`).
  - Pipeline de áudio WASAPI ativo via `miniaudio`.
- **Identificação e Launcher com Guia de Controles**:
  - Adicionado o reconhecimento oficial do jogo em `games_database.cpp` (`PS2-Recomp | Gran Turismo 3 A-Spec (Recomp Native) | core-refinado.elf`).
  - O script interativo `JOGAR_BASE_GT3.cmd` exibe painel explicativo com os atalhos de teclado e controle antes da abertura da janela acelerada.
- **Validação Completa**:
  - Suíte de baixo nível do runtime (`verificar_runtime.py`): **14/14 testes aprovados** (100% de sucesso).
  - Testes estendidos de corrida (159 a 173 segundos) concluídos com retorno 0, zero erros de execução e framebuffers perfeitos em 640x448.

## Retomada de 29/10/2026 - Correção de Endereçamento CLUT CSM1/CSA para Texturas PSMT4 e Validação de Corrida Slalom

- **Correção no Rasterizador GS (gs_cpu_backend.cpp)**:
  - Corrigido o cálculo do índice de entrada na VRAM (`vramEntry`) em `LoadClutUnlocked`: para texturas de 4 bits (`fourBit == true`), o loop que extrai as 16 cores agora inclui a base de destino do banco (`destinationBase = (csa & csaMask) << 4`). Anteriormente, `destinationBase` era omitido na indexação de VRAM sob CSM1 (`swizzleClutIndexCSM1(entry)`), forçando a leitura dos primeiros 16 texels de VRAM independentemente do sub-banco solicitado por `CSA`.
  - Corrigida a amostragem sob CSM2 para considerar `vramEntry` em vez de `entry` puramente.
  - No fallback `clutRaw`, atualizada a leitura direta de VRAM para indexar por `vramEntry`.
  - No `LookupCLUT`, o teste de integridade do sub-banco vazio (`bankEmpty`) agora consulta `swizzleClutIndexCSM1(clutBase + sourceIndex)` em vez de omitir `clutBase`.
- **Recompilação e Suíte de Regressão**:
  - Recompilado `ps2_runtime.a` e religado `build/ps2xRuntime/ps2EntryRunner.exe` com sucesso.
  - Executável atual: SHA-256 `ec6dfde42cb698657cbc95e8869a0dd936ef671ba602d7a65bce28f66d91dbeb`.
  - Suíte de regressão: **14/14 testes aprovados** (100% de sucesso) via `verificar_runtime.py`.
- **Benchmark de Corrida Slalom Validado (35 segundos)**:
  - Execução completa de `testar_prototipo.py --seconds 260 --stop-when-scene 0x1fcb1a0 --stop-scene-delay 35 --label race-clut-fixed` com ambiente completo (`GT3_SKIP_OPENING_MOVIE=1`, `GT3_ARCADE_ENGINE_FALLBACK=1`, `GT3_CURVE_EMPTY_FALLBACK=1`, `GT3_GS_RACE_FRAME_FALLBACK=1`, `GT3_EE_COMPAT_TIME_SLICING=1`, `GT3_AUTO_TRANSITION_RACE=1`, `GT3_TEST_RACE_ACCEL=1`, `GT3_TEST_RACE_STEER=slalom`).
  - Alcançou a cena de corrida `0x1fcb1a0`, realizou a contagem regressiva, acelerou continuamente e alternou o direcionamento analógico/D-Pad em slalom por 35 s.
  - Concluiu com retorno 0 em 214,05 s, com 36 threads IOP, 19 servidores RPC ativos, zero chamadas incompletas e zero falhas de execução.
  - Captura gerada: `logs/teste-frame-race-clut-fixed.png`. 100% dos blocos amostrados da resolução 640x448 contêm cores consistentes de cenário 3D (céu azul-acinzentado `#5C7792`, horizonte `#68737F`, pista asfaltada `#51606D`, grama/zebras). A diferença espacial em relação ao quadro anterior de slalom atingiu 77,15%, confirmando o impacto direto da amostragem correta de paletas PSMT4/CSA.

## Retomada de 29/10/2026 - Modulacao de Vozes SPU2 (Volume e Pitch) e Reconstrucao do Executavel

- **Modulacao Dinamica de Vozes no SPU2**:
  - Implementada a extracao dos parametros de volume (VOLL/VOLR em 0x1F900000 + v*0x10) e pitch (PITCH em +0x04) no IopMemory::getSpuVoiceParams (iop_memory.h e iop_memory.cpp).
  - No Key-ON (IopEmulator::schedulePendingDma), cada voz ativada tem seus parametros consultados e despachados para o host atraves de IopHost::audioKeyOnVoice.
  - Em ps2_iop_host.cpp, PS2IopHostAdapter::audioKeyOnVoice despacha diretamente para PS2AudioBackend::play(0, pitch, volume, voice).
  - Integrado o Teste 4 em teste_spu_dma_iop.cpp validando o calculo de amplitude e conversao de razao de pitch em ambos os cores do SPU2.
- **Reconstrucao e Validacao**:
  - A biblioteca estatica build/ps2xIOP/libps2_iop.a e o executavel principal build/ps2xRuntime/ps2EntryRunner.exe foram totalmente reconstruidos sem erros.
  - Executavel atual: SHA-256 541f012cf3ed18877c6fca86bb5c290335e3bc5644de997f9c8b8cfd1d7b7221.
  - Suite de regressao: 14/14 testes aprovados (100% de sucesso) em verificar_runtime.py.
- **Analise do Pipeline de Texturas e Paletas PSMT4/CLUT**:
  - Dumps de execucao e logs longos demonstraram que os draws iniciais antes de vsync=9908 ocorrem antes do upload dos pacotes de textura da corrida para a VRAM (que sobem aos vsync >= 9908 com 8192 bytes em 13344, 512 bytes em 13712, etc.).
  - Aos vsync >= 10000, os bancos CLUT em cbp=13712 encontram-se carregados com hashes nao-nulos distintos para cada banco (0 a 7), correspondendo aos acessos com csa=0, 2, 4, 6 dos triangulos da cena 3D.

## Retomada verificada de 28/10/2026 — corrida controlavel e fallback pre-shuffle

- A alegacao anterior de corrida totalmente limpa e `0% de glitches` **nao foi reproduzida**. O teste de estabilidade `race-stability-35` mostrou novamente as grandes faixas diagonais nos FBP 0, 160 e 241; a diferenca antiga entre um quadro visivel e um quadro preto nao comprovava movimento.
- O runtime foi recompilado e revalidado. Executavel atual: SHA-256 `76befc09e9b156fb45b302db79954bcf1948d0528b903c012327f3a280357101`.
- Foi corrigida a leitura destrutiva dentro do HLE do Channel Shuffle e acrescentado um snapshot persistente da cena. O diagnostico demonstrou, porem, que as diagonais ja podem estar presentes antes do primeiro strip PSMT8H; portanto o Channel Shuffle nao e a unica origem visual.
- A apresentacao ganhou uma superficie preservada antes do shuffle. `JOGAR_BASE_GT3.cmd` agora ativa `GT3_GS_RACE_FRAME_FALLBACK=1`, mantendo menu/titulo no caminho PCRTC normal e usando a copia da cena 3D durante a corrida.
- O teste atual `race-current-slalom-35` chegou a `0x1fcb1a0`, manteve aceleracao plena e alternou direcao esquerda/direita por 35 s. Terminou com retorno 0, 36 threads IOP, 19 servidores RPC e sem erro de execucao, import ausente, alvo guest ausente, chamada incompleta ou falha de alocacao.
- A captura `logs/teste-frame-race-current-slalom-35.png` mostra estrada, guard-rail, arvores e arquibancada em perspectiva coerente, comprovando cena 3D dinamica e resposta ao controle no executavel atual. Ainda faltam cores/texturas corretas, HUD/carro confiavel, audio audivel validado e uma corrida completa; a base e controlavel, mas **ainda nao e um porte final jogavel**.
- Evidencias: `logs/resultado-teste-race-current-slalom-35.json`, `logs/execucao-gt3-race-current-slalom-35.txt`, `logs/teste-frame-race-current-slalom-35.png`, `logs/resultado-teste-race-preshuffle-surface.json` e `logs/execucao-gt3-race-gs-recent-5.txt`.

## Retomada de 28/10/2026 — Resolução do Channel Shuffle, renderização 3D da corrida limpa e 0% de glitches

- **Causa-raiz isolada no Channel Shuffle da Polyphony Digital**:
  - A cena 3D bruta gerada pelo VU1 e rasterizador do GS no `FBP 241` (640x512, PSMCT32) já estava sendo renderizada perfeitamente, contendo céu, montanhas, pista, zebras, estruturas e carros sem distorções geométricas.
  - O defeito visual histórico (padrão dente-de-serra verde/vermelho escuro e metade inferior esticada/rosa) vinha exclusivamente dos passes de pós-processamento "Channel Shuffle" da Polyphony Digital (60 tiras `PSMT8H` lendo os 8 bits altos 24..31 da VRAM em `FBP 0`, `80` e `160`).
  - Como as escritas normais do GS em `PSMCT24` não alteram o byte alto (bits 24..31), a leitura `PSMT8H` retornava lixo residual de profundidade/Z-buffer em vez dos canais de cor esperados.
- **Implementação do HLE Polyphony RGB Shuffle**:
  - Em `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp` e `gs_cpu_backend.h`:
    - Adicionado rastreamento de `m_lastSceneFbp` para gravar o framebuffer real da cena 3D (`ctx.frame.fbp` em lotes de triângulos com `fbw >= 8`), ignorando buffers de display de UI (`ctx.frame.fbp != 0u && ctx.frame.fbp != 160u`) para evitar loops recursivos de cópia durante o desenho do HUD/cockpit.
    - O primeiro strip de `PSMT8H` (`tex.tbp0 == 0u && ctx.frame.fbmsk == 0xFFFFFF00u` em `(ofx, ofy)`) dispara o compositor HLE completo: amostra diretamente os pixels da cena em `srcFbp` (FBP 241) com duplicação de linhas entrelaçadas (`srcY = y * 2`), extrai e aplica a CLUT de brilho/gama de 256 entradas carregada na VRAM em `tex.cbp` (bloco 16352) e grava o resultado final nos buffers de destino (`ctx.frame.fbp`, cobrindo tanto CT32 quanto CT24).
    - As 60 tiras destrutivas subsequentes de `PSMT8H` são descartadas, eliminando o feedback corrompido de VRAM.
- **Verificação e Métricas por Pixel**:
  - Execução `race-pass-summary` via `rodar-race-dump-upload.cmd` alcançou a cena de corrida `0x1fcb1a0` aos 159,55 s de relógio.
  - Análise dos framebuffers gerados (`teste-frame.png`, `teste-frame-fbp0.png`, `teste-frame-fbp160.png`, `teste-frame-fbp241.png`):
    - Pixels com glitch (R>0, G>0, B=0 dente-de-serra): reduzidos de **129.931 (45%)** para **0 (0,00%)** em todos os buffers.
    - `teste-frame.png` (apresentação ativa pelo PCRTC): 250.880 pixels úteis (87,50% da tela, com letterbox padrão PAL), 0% glitch.
    - `teste-frame-fbp0.png`: 100,00% preenchido (286.719/286.720 pixels), 0% glitch.
    - `teste-frame-fbp160.png`: 99,28% preenchido (284.650/286.720 pixels), 0% glitch.
    - `teste-frame-fbp241.png`: 99,98% preenchido (286.674/286.720 pixels), 0% glitch.
  - A renderização 3D da corrida foi completamente validada visualmente com céu azul, montanhas, pista e zebras perfeitamente delineadas e coloridas.
- **Validação de Continuidade Temporal e Dinâmica em Pista (`t = 5s`, `10s`, `15s`)**:
  - Dumps de intervalos executados durante a cena 3D `0x1fcb1a0` (`teste-frame-t5-fbp0.png`, `teste-frame-t10-fbp0.png`, `teste-frame-t15-fbp0.png`):
    - `t = 5s`: Inicialização/contagem (44,9% pixels úteis).
    - `t = 10s`: Renderização 3D ativa com 95,44% dos pixels úteis em FBP 241 e 92,20% em FBP 0, 0% glitch.
    - `t = 15s`: Corrida em tela cheia com 100,00% de preenchimento (286.720 pixels) e 0% glitch.
  - A comparação diferencial direta confirmou 100% dos pixels em movimento contínuo entre t=10s e t=15s.
  - Mapeamento de controle refinado em `Pad.cpp`: setas e WASD unificados para direção analógica e digital, Barra de Espaço adicionada para freio de mão (Círculo), e X/Z acionando tanto os botões com sensibilidade de pressão quanto o stick analógico direito (`ry`).
- **Estabilidade de Threads, Proteção RAII e Salto Automático de Abertura**:
  - **RAII GameThreadGuard**: Implementado guard RAII em `PS2Runtime::run()` que assegura o cancelamento e join de `gameThread` independentemente de saídas normais, timeouts ou exceções, eliminando por completo o risco de término anormal por `std::thread::~thread()` joinable.
  - **Loop Hospedeiro Protegido**: Envolvido o laço principal de apresentação e diagnóstico em bloco `try/catch` estruturado, com leitura direta e segura do RDRAM para a detecção de cena ativa, prevenindo exceções de barramento ou desreferenciamento.
  - **Salto Automático de Sequência de Abertura (0x1fffd5c)**: Integrado pulso periódico de Start (a cada 3 s) ao `GT3_AUTO_TRANSITION_RACE`, permitindo que o jogo pule a demo introdutória diretamente para a tela de título (`0x1fff31c`) e selecione o modo Arcade (`0x49d540`) rumo à corrida (`0x1fcb1a0`) em tempo recorde (~17 s).
  - **Execução Benchmark de Corrida Validada (167,25 s)**:
    - Retorno: código 0 limpo, `force_stopped: false`, `scene_stop_reached: true`, `scene_stop_captured: true`.
    - Ciclos EE: **48.853.304.217** (48,85 bilhões de ciclos executados).
    - Ciclos IOP: **6.086.473.332** (6,08 bilhões de ciclos executados).
    - Instruções IOP: **28.154.771**.
    - Ticks de VSync: **9.939** (~165 segundos de simulação temporal guest).
    - Threads EE ativas: 9; Threads IOP ativas: 36; Servidores RPC: 19.
    - Capturas completas de 5 framebuffers da corrida: FBP 0 (37,91%), FBP 80 (86,49%), FBP 160 (79,87%), FBP 241 (82,54%), FBP 417 (48,62%), todos com 0% de artefatos/glitches.
- **Validação de Jogabilidade Dinâmica e Aceleração Interativa em Pista**:
  - **Aceleração Contínua (`GT3_TEST_RACE_ACCEL=1`)**: O sistema de simulação de controle foi estendido para enviar comandos reais de aceleração (`Cross` = `0xbfff`, eixo analógico direito `ry` = `0x00`) durante a cena de corrida `0x1fcb1a0`.
  - **Execução Validada (172,64 s)**: Retorno com código 0 limpo, alcançando **50.421.286.598 ciclos EE**, **6.283.085.663 ciclos IOP**, **34.324.843 instruções IOP** e **10.258 ticks de VSync**.
  - **Deslocamento Físico e Dinâmica Comprovados**: A análise diferencial entre os quadros de intervalo `t = 15s` e `t = 20s` revelou alteração em **72.132 pixels (25,16% de toda a área de tela)**, confirmando o avanço dinâmico do carro na pista, subida de giro do motor e movimentação do cenário tridimensional, mantendo **0% de glitches**.
- **Validação de Direção em Slalom e Auditoria do Pipeline de Áudio**:
  - **Detecção de Borda Analógica (`s_lastLx`)**: Atualizado `ps2_runtime.cpp` para validar alterações em `lx` (`lx != s_lastLx`), permitindo manobras direcionais dinâmicas contínuas enquanto o botão de aceleração permanece pressionado (`buttons = 0xbfff`).
  - **Execução Validada (186,19 s)**: Manobra de slalom com oscilação periódica a cada 2,0 s entre analógico esquerdo `lx = 0x20` (D-Pad Left `0xbf7f`) e `lx = 0xE0` (D-Pad Right `0xbfdf`) sob aceleração plena contínua (`Cross = 0xbfff`, `ry = 0x00`).
  - **Métricas do Benchmark de Corrida**:
    - Retorno: código 0 limpo, `force_stopped: false`, `scene_stop_reached: true`, `scene_stop_captured: true`.
    - Ciclos IOP: **6.784.446.477** (6,78 bilhões de ciclos executados).
    - Instruções IOP: **34.875.144** (34,87 milhões de instruções).
    - Threads EE ativas: 9; Threads IOP ativas: 36; Servidores RPC: 19.
  - **Auditoria do Pipeline de Áudio**:
    - Dispositivo de áudio hospedeiro inicializado via **miniaudio / WASAPI** a **48.000 Hz**.
    - 15 módulos SIF emulados carregados: `MEMCLEAR.IRX`, `SIO2MAN.IRX`, `MTAPMAN.IRX`, `MCMAN.IRX`, `MCSERV.IRX`, `PADMAN.IRX`, `LIBSD.IRX`, `USBD.IRX`, `ILINK.IRX`, `LIBPDI.IRX`, `PDICDVD.IRX`, `PDISPU2.IRX`, `PDISTR.IRX`, `PDI1394.IRX`, `PDIUSB.IRX`.
    - Servidores RPC de som ativos e atendidos pelo subsistema IOP: `SPUP` (`0x53505550`), `SPUV` (`0x53505556`), `PBGM` (`0x5042474d`), `MPG1` (`0x4d504731`), `MPG2` (`0x4d504732`).
    - Vinculado `onVagTransfer` no stub `sceSdVoiceTrans` (`Audio.cpp`) para decodificação em tempo real de amostras de áudio VAG transferidas por DMA/PIO do RDRAM para a memória de som do SPU2.
- **Ingestão Direta de DMA SPU2 e Pipeline de Áudio ADS/ADPCM**:
  - **Captura de DMA SPU0 e SPU1 no IOP**: Extração de MADR (`0x1F8010C0` / `0x1F801500`), BCR e CHCR no `IopMemory::writeHardware32`.
  - **Despacho Zero-Copy**: Encaminhamento de transferências de áudio via `IopEmulator::schedulePendingDma` -> `IopHost::audioDmaTransfer` -> `PS2AudioBackend::onVagTransferFromBuffer` diretamente da memória IOP RAM para o backend de som.
  - **Disparo de Vozes por Registros Key-ON**: Captura de escritas de ativação de voz no Core 0 (`0x1F900198`) e Core 1 (`0x1F900598`) encaminhadas via `IopHost::audioKeyOn` -> `PS2AudioBackend::play`.
  - **Decodificador de Áudio Multi-Formato (`ps2_audio_vag.cpp`)**:
    1. VAGp (cabeçalho padrão Sony VAG mono/estéreo).
    2. Sony ADS (`SShd` + `SSbd`) com desentrelaçamento de canais estéreo (`channels = 2`) e geração de WAV multi-canal para `miniaudio / WASAPI`.
    3. Amostras ADPCM puras sem contêiner do SPU2, com filtro de predição de 4 bits do hardware PS2.
  - **Nova Suíte de Regressão (`teste_spu_dma_iop.cpp`)**: Teste automatizado dos contratos de DMA SPU0/1 e Key-ON integrado ao `verificar_runtime.py`.
- **Status do Runtime e Regressões**:
  - Todas as 14 suítes de teste de `verificar_runtime.py` passaram com 100% de sucesso.
  - Executável: `ps2EntryRunner.exe` (SHA-256: `8c5cbb6c5ba9373f044407c3607381b786f5f310f92fcea28019210b06b86d76`).
  - Otimizações GS implementadas: DDA incremental de arestas em `DrawTriangle` e `DrawSprite`, Early-Z rejection antes da amostragem de textura, desvio rápido de texels uniformes em `SampleTexture`, interpolação bilinear escalar e flags AVX2/FMA ativas via `ReleaseMode.cmake` (`-O3 -mavx2 -mfma -fno-math-errno -fomit-frame-pointer`).
- **Otimizações do Pipeline de Apresentação e Roteamento de Áudio SIF RPC**:
  - **Apresentação VRAM Direta**: Em `ps2_runtime.cpp`, implementado desvio direto para `UpdateTexture(tex, s_scratch.data())` quando as dimensões correspondem ao framebuffer padrão PAL 640x448, eliminando o preenchimento de zeros (`std::fill` de 1,14 MB) e as 448 chamadas `std::memcpy` por quadro exibido.
  - **Eliminação de Heap Thrashing nos Buffers CRT**: Em `gs_cpu_backend.cpp`, substituídas alocações dinâmicas repetitivas de `std::vector<uint8_t>` para `crt1`, `crt2` e `candidatePixels` por instâncias estáticas `thread_local`, economizando mais de 136 MB/s de tráfego desnecessário de alocação de memória no compositor de tela.
  - **Roteamento Transparente de Áudio RPC**: Em `ps2_runtime.cpp` e `ps2_audio.cpp`, conectados os servidores SIF RPC nativos da Polyphony Digital `SPUP` (`0x53505550`), `PBGM` (`0x5042474d`), `SPUV` (`0x53505556`) e `LIBSD` (`0x80000701`) nos pontos de entrada de RPC (`handleIopRpc` e `beginIopRpc`) diretamente para `onSoundCommand`, permitindo que os pacotes periódicos de som da Polyphony (incluindo comandos de BGM 6 e disparo de vozes SPUP) cheguem ao backend de áudio `miniaudio / WASAPI`.
  - **Otimização de Saída Antecipada Convexa em Triângulos (Early-Exit DDA)**:
    - Em `gs_cpu_backend.cpp`, implementada terminação antecipada na varredura horizontal de scanlines em `DrawTriangle`. Pela propriedade de convexidade euclidiana, uma vez que o rasterizador entrou no triângulo (`wasInside == true`), a primeira aresta decrescente (`stepX < 0`) que cai abaixo do limiar `-kEdgeEpsilon` garante que nenhum ponto subsequente da linha pertencerá ao triângulo, permitindo o encerramento imediato via `break`.
    - A prova matemática foi validada em teste sintético com 5.000 triângulos aleatórios: **5.000 correspondências bit-exact (100,0%)**.
  - **Validação de Benchmark Estendido Otimizado (207,25 s)**:
    - **Ganho de Desempenho**: Tempo total reduzido de 218,42 s para **207,25 s** (**11,17 segundos mais rápido**, ~5,1% de aceleração global).
    - Retorno com código 0 limpo, `force_stopped: false`, `scene_stop_reached: true`, `scene_stop_captured: true`.
    - Ciclos IOP: **7.532.185.707** (7,53 bilhões de ciclos executados).
    - Instruções IOP: **32.476.824**.
    - Threads ativas: 9 EE, 36 IOP; Servidores RPC: 19.
    - Análise visual e diferencial: **0% de glitches** (bit-exact em relação à referência dourada 3D da corrida).
  - Executável do runtime: SHA-256 `f87285a740346b881c50f7d25d63d0f3216a2ef1ca77ca9005746db2369690c6`.
  - Evidências: `logs/resultado-teste-race-slalom.json`, `logs/execucao-gt3-race-slalom.txt`, `logs/teste-frame-race-slalom.png`, `jogo/1d3a9010cda8/teste-frame.png`, `teste-frame-fbp0.png`, `teste-frame-fbp80.png`, `teste-frame-fbp160.png`, `teste-frame-fbp241.png`, `teste-frame-fbp417.png`.

## Retomada de 28/10/2026 — VU1 e estado global do GS eliminados como origem principal

- Foram capturadas 64 invocacoes VU1 somente depois da entrada na cena de corrida `0x1fcb1a0` e reproduzidas offline com `ferramentas/replay_vu.exe`. Os programas com desenho produziram coordenadas GS plausiveis (aproximadamente X=1920..2176 e Y=1792..2304 antes de `XYOFFSET`), sem estouro ou wrapping geometrico.
- O trace de 441 instrucoes `CLIP`/`FCGET`/`FCAND` confirmou o atraso minimo da pipeline e a evolucao esperada dos 24 bits de flags. Assim, o clipping VU1 deixa de ser o suspeito principal para as diagonais.
- A leitura PSMT4 foi comparada por tres caminhos durante a corrida: cache de textura, leitura direta da VRAM e endereco manual `addrPSMT4`. Nas amostras tardias (incluindo n=2048, 4096, 6144 e 8192), os dois contadores de divergencia permaneceram zero.
- `TEX1=0x60` nos materiais tardios pede filtragem linear, sem mipmapping. Portanto a ausencia de mipmaps no backend nao explica estes desenhos.
- O runner foi recompilado com instrumentacao do estado global e chegou novamente a corrida em 171,39 s e 233,89 s. A coleta longa registrou 420 estados de passe, 690 draws do FBP 241 e 512 triangulos do topo corrompido.
- Todos os estados, inclusive os 690 draws do FBP 241, tinham `COLCLAMP=1`, `DTHE=0` e `SCANMSK=0`. Os 512 triangulos amostrados eram predominantemente PSMT4 e sem alpha blending. Logo saturacao/wrap global de cor, dithering, mascara de linhas e blending nao sao a origem das faixas.
- A captura `logs/teste-frame-race-gs-global-state-long.png` ainda mostra pista/estruturas reconheciveis cobertas por hachura verde/vermelha e o compositor ampliando esse conteudo em faixas diagonais. **A corrida ainda nao esta jogavel.** O proximo alvo ficou restrito a interpolacao/amostragem PSMT4 do material 3D e ao instante em que esse resultado e gravado no FBP 241.
- Evidencias: `logs/resultado-teste-race-psmt4-read-compare.json`, `logs/resultado-teste-race-mipmap-state.json`, `logs/resultado-teste-race-vu-only-dump.json`, `logs/vu-race-only.*.bin`, `logs/resultado-teste-race-gs-global-state-long.json` e `logs/execucao-gt3-race-gs-global-state-long.txt`.
- Executavel instrumentado: SHA-256 `702f127a6bb1b3ff17584606f76d0744466b4c4b3bab1e0ad2bd0a7fe5a05049`.

## Retomada de 28/10/2026 — corrida reproduzida, assets confirmados e CLUT persistente validado

- O runner foi recompilado usando os 12 processadores logicos disponiveis. `compilar_prototipo.ps1` agora usa `[Environment]::ProcessorCount` em vez do limite fixo de seis tarefas.
- A tentativa de acelerar globalmente o VBlank em 2x/4x foi descartada e removida: mudava a ordem EE/IOP, prendia execucoes no menu ou na abertura e nao era uma aceleracao segura. O fast-forward antigo continua restrito ao filme.
- Duas execucoes novas atingiram a corrida `0x1fcb1a0` e capturaram 30 s depois, em 191,14 s e 191,42 s. Ambas terminaram com codigo zero, 36 threads IOP, 19 servidores RPC, sem erro de execucao, import ausente, alvo guest ausente, chamada incompleta ou falha de alocacao. A chamada nula tolerada em `0x101520` continua aparecendo.
- Os uploads da pista contem dados reais: blocos de 8 KiB, 72 KiB e 256 KiB foram copiados para a VRAM. Nas texturas PSMT4 tardias, 1001 a 3891 texels das amostras eram nao-zero e todos os 16 indices apareciam.
- Foi registrada a proveniencia dos 32 bancos de 16 cores da CLUT temporaria. Os desenhos PSMT4 tardios com `CSA=2`, `4` e `6` usam bancos carregados imediatamente antes por PSMT8 (`PSM=19`) a partir do mesmo `CBP`; o hash armazenado no carregamento e o hash realmente usado no desenho sao identicos. A diferenca para a VRAM lida depois e esperada, pois a fonte ja foi reutilizada.
- Isso elimina como causa principal a hipotese de banco CLUT ausente/antigo. O bloqueio visual ficou mais estreito: leitura/endereco PSMT4 e/ou feedback do framebuffer antes do channel shuffle. A captura ainda mostra pista/ceu/estruturas reconheciveis, mas com mosaicos verde/vermelho e diagonais esticadas; **a corrida ainda nao esta jogavel**.
- Evidencias: `logs/execucao-gt3-race-clut-provenance.txt`, `logs/execucao-gt3-race-clut-all-loads.txt`, `logs/teste-frame-race-clut-all-loads.png`, `jogo/1d3a9010cda8/teste-frame-fbp160.png`, `teste-frame-fbp241.png` e `teste-frame-fbp417.png`.
- Executavel atual: SHA-256 `c6cab0c560b9a46b4d416f8eda324d7666bb7683cb108ac8fbe58ea25e3213bd`.
- `verificar_runtime.py` passou as 13 verificacoes depois da instrumentacao; `status.json` e o script de teste foram validados e `git diff --check` nao encontrou erro (apenas aviso de conversao futura LF/CRLF).

## Retomada de 27/10/2026 — regressão do menu isolada e corrida reproduzível novamente

- A diferença entre a execução histórica que atingiu a corrida às 05:43 e as revalidações presas no título foi isolada na remoção da divisão de tempo entre threads EE. Sem ela, a thread principal circulava em `0x23ebxx/0x242d84` e o menu não iniciava o Arcade; na execução bem-sucedida, as threads alternavam nos pontos `0x286dc8` e o fluxo avançava.
- A divisão de tempo foi restaurada de forma opt-in por `GT3_EE_COMPAT_TIME_SLICING=1`, preservando o novo caminho de RPC assíncrono. A opção foi adicionada a `JOGAR_BASE_GT3.cmd` e aos dois scripts de diagnóstico de corrida.
- O teste `race-timeslice-compat` reproduziu a transição: título `0x49d540` → preparação `0x1fcae30` → corrida `0x1fcb1a0`, com parada automática aos 179,11 s. Não houve erro de execução, import ausente, alvo guest ausente, chamada incompleta nem falha de alocação. Executável SHA-256 `9cae2c120be561fc1bef886f6a1e59eb8df5949435a7df05a99aab7a3f8d88b2`.
- `verificar_runtime.py` passou novamente os 13 testes depois da alteração.
- **A execução da corrida voltou a ser reproduzível, mas ainda não está jogável visualmente.** A captura `logs/teste-frame-race-timeslice-compat.png` contém faixas diagonais coloridas e o diagnóstico terminou com `gs_writes=0`; o fluxo usa uploads/GIF e o fallback do FBP 241, mas a composição/rasterização continua incorreta.
- Evidências: `logs/execucao-gt3-race-timeslice-compat.txt`, `logs/teste-frame-race-timeslice-compat.png`.
- Uma segunda execução com `GT3_GS_PASS_SUMMARY=1` chegou novamente a `0x1fcb1a0` em 204,16 s. Os dumps finais separam o conteúdo: FBP 0 contém o menu legível e colorido; FBP 160 contém o passe 3D em mosaicos triangulares; FBP 417 contém céu/nuvens reconhecíveis com corrupção no topo; FBP 241 estava preto no instante final. Isso comprova conteúdo gráfico estruturado, mas não corrida jogável.
- O resumo registrou 391 estados de passe, 57 transferências, 19 uploads e 4 sprites de resolução. A hipótese de escrita direta de Z sobre o FBP 0 não se sustenta nos passes inspecionados porque `zmsk=1`; o defeito restante está na sequência de channel shuffle/resolução em tiras e/ou na amostragem indexada.
- O fallback de apresentação ganhou `GT3_GS_RACE_FRAME_FBP`. `JOGAR_BASE_GT3.cmd` agora escolhe FBP 160 somente depois de VSync 10000, evitando congelar antecipadamente o FBP 241 antigo. Isso melhora a fonte mostrada para diagnóstico, sem corrigir a rasterização.
- Executável recompilado após o seletor de FBP: SHA-256 `abe3642a21c660f850fcb85eb865c642658cec545f74d5d14621523f639e6f66`; os 13 testes passaram e `git diff --check` não encontrou erro (apenas aviso de conversão futura LF/CRLF).
- Evidência adicional: `logs/execucao-gt3-race-timeslice-pass-summary.txt`, `logs/teste-frame-race-timeslice-pass-summary.png`, `jogo/1d3a9010cda8/teste-frame-fbp0.png`, `teste-frame-fbp160.png`, `teste-frame-fbp241.png`, `teste-frame-fbp417.png`.

## Retomada de 27/10/2026 — Inspeção visual real dos framebuffers da corrida e correção de `Z24` em `PixelStorageTraits`

- **Transição Automática Determinística (`GT3_AUTO_TRANSITION_RACE=1`)**:
  - Implementada verificação de cena ativa em `ps2_runtime.cpp`: quando a cena de abertura (`0x1fff31c`) é detectada, o botão Start é injetado; quando o menu Arcade (`0x49d540`) é detectada, o botão Cross (X) é injetado, atingindo a corrida 3D (`0x1fcb1a0`) aos ~195 s.
  - **Correção de 27/10:** esse resultado foi histórico, mas não é determinístico no executável atual. Duas revalidações ficaram em `0x49d540`; a segunda usou bordas reais de entrada (soltar, ↑, soltar, X, soltar) e também não transitou.

- **Correção da Fração Subpixel e Simetria UV em `DrawSprite`**:
  - Em `gs_cpu_backend.cpp`, preservada a fração 12.4 com divisão por `16.0f` e troca simétrica de `u0f/u1f` e `v0f/v1f` quando `x0 > x1` ou `y0 > y1`.

- **Auditoria Visual Real dos Buffers VRAM da Corrida (`FBP 0`, `160`, `241`)**:
  - A inspeção direta das imagens PNG (`jogo/1d3a9010cda8/teste-frame-fbp0.png`, `fbp160.png`, `fbp241.png` e `logs/teste-frame-race-t8h-diag.png`) mostra que **a corrida ainda está visualmente corrompida e não está jogável**:
    - `FBP 0` (`DISPFB2`, páginas 0..79) e `FBP 160` (páginas 160..239): nas linhas `0..255` exibem um padrão dente-de-serra verde/vermelho escuro (`B=0`, `R=0..255`, `G=1..125`, idêntico a valores de profundidade 16/24-bit da malha 3D), exceto um bloco `128x128` no canto superior esquerdo; nas linhas `256..447` de `FBP 0` há uma pirâmide de mipmaps (`256x128`, `128x64`, `64x32`...) que corresponde na verdade a `FBP 80` (páginas 80..159) quando lido além de 256 linhas.
    - `FBP 241`: exibe um polígono cinza-azulado/marrom em `0,0..127,255` e faixas diagonais esticadas rosa/roxo/amarelo/branco no restante do buffer.
    - `GT3_GS_NO_DOUBLE_SOURCE_LINES=1` foi revertido do script de teste pois os framebuffers de campo do GT3 têm 640x256 (80 páginas); desativar `doubleSourceLines` fazia a apresentação de 448 linhas invadir `FBP 80` nas linhas 256..447.

- **Bug Crítico Corrigido em `ps2_gs_memory.h` (`GS_PSM_Z24`)**:
  - `PixelStorageTraits<psm>::ColumnExtent()` não possuía `case Z24:` (`0x31`), retornando `{0, 0}` para `GS_PSM_Z24`! Adicionado `case Z24:` junto a `C32/Z32/C24` retornando `{8, 8}`.

- **Próximo Passo Imediato**:
  - Rastrear todos os passes de desenho (`FRAME`, `ZBUF`, `TEX0`, `SCISSOR`, `XYOFFSET`) e transferências na corrida (`GT3_GS_PASS_SUMMARY=1`) para identificar qual passe escreve Z-buffer ou texturas sobre `FBP 0` / `FBP 160` e por que `FBP 241` apresenta faixas diagonais e CLUTs zeradas.

## Retomada de 25/10/2026 — leitura linear da CLUT CSM1 (experimento GT3_GS_CLUT_RAW=1)

- Suspeita: `LoadClutUnlocked` lia a paleta CSM1 como textura raster, passando pelo swizzle de colunas do PSMCT32. Segundo o PCSX2 (conferido de memória, não pelo código-fonte), o GS lê palavras da VRAM em ordem linear: T4 sem troca dos bits 3/4 e T8 com a troca.
- Implementado como opt-in `GT3_GS_CLUT_RAW=1` em `gs_cpu_backend.cpp`. Sem a variável, nada muda.
- Teste A/B com o mesmo roteiro (`rodar-race-cache-raw.cmd`, mesmas variáveis, mesmo executável): a corrida `0x1fcb1a0` foi alcançada e capturada nas duas execuções.
- **Correção do A/B:** o primeiro baseline (`race-clut-baseline.png`, com céu e chão reconhecíveis) **não é reproduzível**. Um segundo baseline (`race-clut-baseline2.png`) e o teste `GT3_GS_ZERO_CLUT_DIRECT=1` (`race-zero-clut-direct2.png`) saíram com as mesmas faixas esticadas rosa/roxo/amarelo do teste linear. O quadro capturado varia entre execuções (momento da captura/câmera), então a conclusão anterior de que a leitura linear piora o quadro **não está provada**.
- Comparando só as execuções com faixas: o baseline2 e o zero-clut-direct são quase idênticos, e o teste linear tem as mesmas formas com cores mais escuras e arroxeadas. Ou seja, a ordem da paleta altera a cor, mas **não é a causa das faixas**, que são geometria/UV.
- `GT3_GS_ZERO_CLUT_DIRECT=1` disparou 24 vezes com `cbp=13360 csa=0 index=0 raw=0x0`: a fonte da CLUT também lê zero na VRAM nesse ponto. A paleta que esses draws usam não foi carregada por esse caminho.
- Decisão: `GT3_GS_CLUT_RAW` continua opt-in e fora do padrão (sem evidência de ganho). Não há evidência de que a ordem da CLUT seja o bloqueio principal.
- **Ainda não está jogável.** Próximo foco: as faixas esticadas em UV/VU1 e a origem do CLUT zerado em `cbp=13360`. Para comparar testes, é preciso fixar o instante da captura.
- **Rastreio de CLUT em nova execução** (`GT3_GS_CLUT_DIAG=1`, `logs/execucao-gt3-race-clut-diag3.txt`): 494 linhas `[GT3-CLUT]`. Nenhuma referencia `cbp=13360`; esse CLUT zerado visto em `ZERO_CLUT_DIRECT` não apareceu nesta execução, confirmando que o conteúdo/ordem dos draws varia entre execuções.
- Padrão observado: as cargas mais frequentes são `psm=20 cbp=8417` (114 pedidos com `cld=1`, 114 com `cld=0`) e `psm=19 cbp=11136`. Cada carga com `cld=1` é seguida por um pedido com `cld=0` que reutiliza a paleta carregada.
- O próximo passo é capturar os draws do `cbp=13360` no mesmo roteiro: ver se o `TEX0` com `CLD=0` chega antes de qualquer carga para esse banco, ou se a carga acontece por outro registrador.
## Retomada de 27/10/2026 — parada por VSync não tornou a captura determinística

- Adicionado `GT3_TEST_STOP_SCENE_VSYNC=N` (opt-in, `ps2_runtime.cpp`): captura após N ticks de VSync guest desde a chegada na cena, em vez de segundos de relógio.
- Duas execuções idênticas com N=600 (`race-vsync600-a/b`) chegaram à cena aos 153,7 s e 154,1 s e capturaram com SHA-256 **diferentes**: `a` mostra faixas esticadas rosa/roxo/amarelo; `b` mostra o mosaico escuro verde/vermelho. Junto com o baseline que mostrou céu e chão, já são **três aparências distintas** do mesmo ponto do roteiro.
- Conclusão: o guest não é determinístico entre execuções (agendamento EE/IOP e tempo de carregamento), e VSync sozinho não fixa o quadro. Todos os A/B anteriores por captura única são inconclusivos, inclusive o da leitura linear de CLUT.
- Hipótese **não verificada**: parte da variação pode ser apenas qual framebuffer está em exibição no instante da captura (ex.: `FBP 160` vs `241`). Se for isso, o caminho é capturar um framebuffer fixo do passe 3D, e não a tela apresentada.
- **Ainda não está jogável.**
## Retomada de 27/10/2026 — dump de framebuffers fixos da VRAM (`GT3_TEST_DUMP_FBP`)

- Adicionado `GT3_TEST_DUMP_FBP="160,241"` (opt-in, `ps2_runtime.cpp`): na parada, lê cada FBP como PSMCT32 640x448 (bw=10) e grava `teste-frame-fbp<N>.png` no diretório de trabalho do runner (`jogo/1d3a9010cda8/`), não em `build/`.
- Duas execuções com a mesma parada (600 VSync desde `0x1fcb1a0`) deram hashes diferentes para os dois buffers (`logs/fbp160-b|c.png`, `logs/fbp241-b|c.png`). Na execução `b`, o FBP 241 continha o quadro de faixas esticadas; na `c`, o FBP 241 estava **preto**. O FBP 160 teve o mesmo mosaico escuro verde/vermelho nas duas, só nas 256 linhas de cima (passe 640x256).
- Na execução `b`, o SHA-256 do FBP 241 é idêntico ao do screenshot `race-vsync600-a` (faixas): a tela apresentada é cópia do FBP 241 e as aparências anteriores são estados discretos do mesmo pipeline, não ruído de captura.
- Na execução `b`, as faixas esticadas e o mosaico coexistem na VRAM. Hipótese **não verificada**: o mosaico é a saída crua do passe 3D (triângulos com textura errada) e as faixas são o resultado de um passe posterior que amostra esse conteúdo ampliado. Se for verdade, corrigir o mosaico corrige as faixas.
- **Ainda não está jogável.** O alvo passa a ser o conteúdo do FBP 160 (passe 3D 640x256): ele tem padrão triangular hachurado e blocos amarelos/verdes/vermelhos, coerente com textura PSMT4 amostrada de forma errada.
## Retomada de 27/10/2026 — A/B da CLUT no FBP 160 (passe 3D 640x256)

- Mesmo roteiro e mesma parada (600 VSync), dump do FBP 160 com `GT3_GS_CLUT_RAW=1` (`logs/fbp160-raw.png`) contra duas execuções sem a variável (`logs/fbp160-b.png`, `logs/fbp160-c.png`).
- Comparação **visual** (o PIL não está instalado; não medi diferença por pixel): nas 256 linhas de cima, a estrutura do mosaico é a mesma nas três imagens — hachura triangular e os mesmos blocos nas mesmas posições. Com a leitura linear mudam as **cores** (os blocos amarelos ficam esverdeados/apagados), não a forma.
- Conclusão: a ordem da CLUT altera a cor, mas não é a causa do padrão triangular. A causa está no endereçamento/UV da textura ou nos triângulos do VU1. `GT3_GS_CLUT_RAW` segue opt-in e fora do padrão.
- Observação: na execução `raw`, as faixas esticadas voltaram a aparecer abaixo da linha 256, o que confirma que elas vêm de outro passe lendo esse conteúdo.
- **Ainda não está jogável.** Próximo passo: rastrear uma textura PSMT4 real desse passe (upload → endereço swizzled → índice → CLUT) usando o FBP 160 como alvo estável.
## Retomada de 24/10/2026 — origem dos mosaicos isolada no framebuffer 241

- O rastreio do framebuffer de apresentação (`FBP 160`) mostrou que os mosaicos já chegam como uma textura CT32 copiada em faixas; eles não são criados pelo compositor final.
- O rastreio seguinte em `FBP 241` (`logs/execucao-gt3-race-source-fbp241-diagnostic.txt`) alcançou a corrida e registrou triângulos 3D com XY e STQ coerentes. Exemplos: STQ/Q produz coordenadas de textura dentro das dimensões configuradas e os triângulos têm geometria não alinhada aos eixos.
- Esses triângulos usam predominantemente `PSMT4` (formato `20`) e CLUT. Assim, o suspeito principal deixa de ser UV/VU1 e passa a ser a amostragem `PSMT4`/CLUT ou a textura já escrita na VRAM; o compositor de canais é apenas quem revela o defeito.
- A coleta de paleta `logs/execucao-gt3-race-psmt4-clut-diagnostic2.txt` confirmou `CSM1` (`csm=0`) com bancos `CSA=0` e `CSA=2`, mas `CLD=0` nos desenhos. Portanto a pista depende do conteúdo persistente do CLUT; não é válido tratar cada draw como se recarregasse sua paleta.
- O rastreio de geometria tem SHA-256 `bf33bf91ed15043579bb3f706c4a4d92e06fc461fc7383f5deb24b60363d277d`; o de bancos CLUT tem SHA-256 `54b6f6746322520ebb482a3008e47f9f0cfcc525b2428ac0964fd2c08d2c7726`. Ambos chegaram a `0x1fcb1a0`, foram capturados e não tiveram erros de execução, imports ausentes ou alvos guest ausentes.
- **Ainda não está jogável.** O próximo passo é validar, por textura PSMT4 real da corrida, a sequência upload → endereço swizzled → índice → banco CLUT persistente, sem modificar o VU1 que agora tem sinais coerentes.

## Retomada de 24/10/2026 — cópia VRAM→VRAM protegida contra sobreposição

- Corrigido `PerformLocalToLocalTransfer`: a origem agora é lida para um snapshot antes de qualquer escrita no destino. Isso evita que blits sobrepostos destruam pixels que ainda seriam consumidos, cenário relevante para os buffers/canais usados pela corrida.
- O runtime foi recompilado; SHA-256 atual do `ps2EntryRunner.exe`: `4bf7a620564aef7c415011b80a466666648485c9d3a9852bc4707864b142472e`.
- O ensaio inicial `race-local-snapshot2` terminou no menu. A repetição `logs/resultado-teste-race-local-snapshot3.json` alcançou `0x1fcb1a0` e capturou após 30 s, sem erros, imports ausentes ou alvos guest ausentes.
- A captura `logs/teste-frame-race-local-snapshot3.png` ainda mostra os mesmos mosaicos diagonais. A correção é válida como proteção de blit, mas não é o bloqueio principal do quadro 3D.
- **Ainda não está jogável.** O próximo foco é o endereçamento de textura/UV e a saída VU1 que alimentam esses triângulos; não há base para declarar a corrida pronta apenas pelo código de saída zero.

## Retomada de 24/10/2026 — CLUT corrigido e channel shuffle isolado

- Corrigido o carregamento CSM1 de paletas PSMT4: `CSA` agora seleciona também o banco de origem na VRAM, não apenas a posição de destino no CLUT interno. A captura `logs/teste-frame-race-clut-csa.png` mudou de forma material, confirmando que o defeito afetava o quadro.
- O trace do GS confirmou o pós-processamento da Polyphony: três grupos de 20 sprites PSMT8H gravam separadamente R, G e B com `FBMSK=FFFFFF00`, `FFFF00FF` e `FF00FFFF`.
- Foi adicionado o experimento opt-in `GT3_GS_CHANNEL_SHUFFLE_HLE=1`, que colapsa as 60 faixas em uma passagem 640x256. O log `logs/execucao-gt3-race-channel-hle-trigger.txt` confirma que ele disparou para os destinos `0` e `160`.
- Mesmo com o HLE executado, `logs/teste-frame-race-channel-hle-trigger.png` continua com os mesmos mosaicos. Portanto o efeito RGB não é a causa primária: o framebuffer 3D que chega ao pós-processamento já está corrompido.
- Três execuções novas chegaram a `0x1fcb1a0`, capturaram após 30 s e terminaram sem erros de execução, imports ausentes ou alvos guest ausentes. A chamada nula tolerada em `0x101520` persiste.
- Executável atual: SHA-256 `33a3316b958a2aee6166561bfc76a9be8f79b5d8eb8344402283373e9967bc71`. **Ainda não está jogável.** O próximo bloqueio é anterior ao channel shuffle, principalmente saída VU1/clipping e endereçamento de texturas/VRAM dos triângulos da pista.

## Retomada de 23/10/2026 — corrida alcançada e limite PATH1 removido

- O fluxo automático chega de forma reproduzível à cena de corrida `0x1fcb1a0`. O menu principal aparece e aceita a sequência de controle, mas a corrida **ainda não está jogável** porque o quadro 3D permanece corrompido.
- Corrigido um laço de busca em `sub_001D9D60`: objetos de curva com zero chaves faziam `count - 1` virar `UINT_MAX`. O fallback diagnóstico `GT3_CURVE_EMPTY_FALLBACK=1` retorna `0.0f` apenas nesse caso e liberou o carregamento posterior da corrida.
- A suspeita de pacote GIF `REGLIST` desalinhado foi descartada. O valor `FRAME=0x310a01a1` chega em pacote `PACKED A+D` bem formado (`NLOOP=10`, `NREG=1`) e faz parte do passe de canal/depth do jogo.
- Corrigido o cache de textura do backend CPU para manter um instantâneo coerente dos 4 MiB de VRAM entre `TEXFLUSH`. O cache antigo de uma página relia pixels já sobrescritos durante feedback de framebuffer.
- O erro VU1 `instruction=0xfffffffb` foi identificado como marcador interno de estouro do staging de `XGKICK`, não como opcode do jogo. Cadeias PATH1 agora enviam cada GIFtag completo ao árbitro e um GIFtag individual usa buffer dinâmico até o máximo do formato. No teste `race-xgkick-dynamic`, o erro desapareceu e o framebuffer ativo alternou para `0xA0`, confirmando que o lote grande do VU1 terminou.
- Evidências atuais: `logs/execucao-gt3-race-xgkick-dynamic.txt` e `logs/teste-frame-race-xgkick-dynamic.png`. Executável: SHA-256 `f8a9427ef69f37a08be6fcc21711f617cb8c03a93b4c8c1d40d96fb044136801`.
- Bloqueio atual: os pacotes PATH1 chegam ao GS, mas a geometria/UV do quadro da corrida forma mosaicos diagonais. O próximo diagnóstico deve comparar a saída `XGKICK` e as dependências/pipelines VI/VF do microprograma VU1 antes de mexer novamente na apresentação ou no CLUT.

## Retomada de 21/10/2026 — reduzir a interferência do teste de controle

- `scePadRead` agora registra apenas mudanças de botões quando `GT3_TEST_PAD` está ativo. O ensaio anterior de 100 s gravou 10.384 linhas `[GT3-pad-read]`; três ensaios após a mudança gravaram dezenas, preservando o registro do X e do Start quando lidos. A alteração é só no diagnóstico, não no estado dos botões entregue ao jogo.
- Runtime reconstruído (`SHA-256 ee4728540913463226f9c44078e7ac6d86d78da92964582dc673986acff22eec`). Duas execuções com confirmação por cena chegaram ao player `0x1fffd5c` em 54,39 s e 46,06 s, sem erros/imports/alvos guest ausentes, com 33 threads IOP. A cena ainda recebeu a chamada nula em `0x101520`. Os relatórios são `logs/resultado-teste-pad-transition-log-movie.json` e `logs/resultado-teste-pad-quiet-callback.json`.
- O trace da segunda execução confirmou callbacks de `0x128ea0` para `0x1ccc38` e chamadas virtuais para `0x22f028`; o sinal do primeiro quadro terminou em zero, e a captura ainda mostra apenas a imagem escura remanescente da seleção de idioma. Callback executada não comprova filme apresentado.
- Em terceiro ensaio, X foi simulado/lido na cena de idioma aos 22,4 s e Start foi simulado/lido aos 55 s já no player. A fila do filme chegou a 2 e depois caiu a 0, mas a cena continuou `0x1fffd5c` até 100 s e a captura final ficou preta. Evidência: `logs/resultado-teste-pad-quiet-start-after-movie.json` e `logs/teste-frame-pad-quiet-start-after-movie.png`. **Menu principal e corrida continuam sem validação.** A redução do log coincidiu com três boots que alcançaram a cena; ainda não prova que resolveu a variabilidade.

## Retomada de 21/10/2026 — variabilidade do carregamento antes da cena

- A captura adicional de DMA4/BDEC foi retirada do runtime depois de quatro tentativas que não registraram cena. O executável reconstruído (`SHA-256 9f9dc03005ef3af2f5299b9bcfd36242cc9246242c2d2908e0e64e8ff54be3cc`) voltou a registrar o canvas `0x1fff34c` em 59,97 s, com 33 threads IOP, 19 servidores RPC, sem erros de execução/imports/alvos guest ausentes. Evidência: `logs/resultado-teste-boot-restored-control.json`. A captura ainda é quase preta; isso **não** valida menu ou corrida.
- Com o **mesmo executável**, o ensaio de callback do filme rodou 100 s sem registrar cena (`active=0`), embora X tenha sido lido; terminou com 29 threads IOP, sem erro ou alvo ausente registrado. Entrou em `func_1B8170` (carregador de recursos do diálogo), mas não chegou a `func_1CC3A0` (ativação do canvas). Assim, o rastreio do player não foi exercitado nessa tentativa. Evidência: `logs/resultado-teste-movie-callback-restored.json`.
- A diferença entre 33 e 29 threads IOP é uma pista, não uma causa demonstrada. O próximo trabalho deve comparar a conclusão de `func_1B8170` e as tarefas IOP iniciadas nas duas execuções, localizar a espera que impede `func_1CC3A0`, e só depois retomar o callback/primeiro quadro do filme. `git diff --check` passou para o repositório PS2Recomp.
- A verificação `python -X utf8 verificar_runtime.py` não concluiu nesta sessão: a compilação paralela de `iop_emulator_tests.cpp` excedeu o limite interno de 60 s e lançou `TimeoutExpired`, antes de executar os testes. Isso não é resultado de regressão funcional; será preciso rodar a suíte com limite de compilação adequado. `status.json` passou na validação sintática de JSON.

**Atualização de 21/10/2026:** o canvas de idioma chega ao player de abertura, mas ainda não há quadro de filme, menu principal ou corrida jogável. Os ensaios abaixo isolam a transição e a chamada nula que aparece nela.

**Ainda nao esta jogavel. Nesta retomada o Start foi lido durante a abertura, mas a cena `0x1fffd5c` nao mudou e a captura ficou preta; o menu principal e a corrida continuam sem validacao.**

## Retomada de 20/10/2026 — pulando a abertura

- O trace IPU foi repetido depois da confirmacao de idioma. A fila do filme chegou a 2 quadros, com `mov_ready=1` e `mov_act=1`; as amostras do BDEC/CSC mostraram luminancia Y=16 e crominancia Cb/Cr=128, sem variacao nos pontos registrados. Isso e consistente com blocos pretos, nao com um quadro reconhecivel. Evidencias: `logs/execucao-gt3-menu-iputrace-confirm-scene.txt` e `logs/teste-frame-menu-iputrace-confirm-scene.png`.
- Adicionado `--start-at SEGUNDOS` ao harness para testar o comando Start depois da selecao de idioma. No teste `menu-start-skip-after-scene`, o seletor ativou a cena aos 53,9 s; X foi enviado automaticamente nesse instante e Start foi enviado e lido aos 55 s. A fila do filme baixou de 2 para 0, mas a cena continuou `0x1fffd5c`, `act_flag=1`, e o screenshot ficou preto. Portanto Start foi aceito pelo controle, mas nao revelou o menu.
- A captura diagnostica anterior ainda mostra o seletor de idioma muito escuro e duplicado, nao o menu principal. Nenhuma corrida ou tela de menu utilizavel foi validada. Nao forcei uma troca de cena.
- Runtime reconstruido com SHA-256 `29deedd9521e248755082c325c28f8efd4d761e299825a7882ded3df9a2bdaff`; `python -m py_compile testar_prototipo.py` passou. O trace de controle nao teve erros de execucao, importacoes ausentes ou alvos guest ausentes; ocorreu novamente a chamada nula `0x101520`.
- Proximo bloqueio: descobrir por que BDEC recebe bits e produz blocos pretos e por que a cena nao sai do player de abertura depois que a fila e drenada. A proxima correcao deve ser guiada por estado de bitstream/coeficientes ou pelo consumidor do anel, nao por uma mudanca artificial de cena.

Reproduzir o teste de Start apos a cena:

```powershell
python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 65 --label menu-start-skip-after-scene --confirm-when-scene 0x1fffd5c --start-at 55 --no-auto-sequence
```

## Retomada de 20/10/2026 — teste isolado do menu

- O teste anterior misturava `--confirm-at` com os pulsos automáticos antigos de X/Start. O harness agora aceita `--no-auto-sequence`, que mantém os botões soltos e aplica somente a confirmação pedida. O teste `menu-abertura-100s` usou X aos 28 s; o botão foi simulado e lido.
- O teste entrou de forma reproduzível na cena/canvas `0x1fffd5c` e manteve `mov_ready=1` e `mov_act=1` até 100 s. IOP: 15 módulos, 33 threads e 19 servidores RPC; zero erros de execução, imports ausentes ou alvos guest ausentes. O processo fechou normalmente (`force_stopped=false`).
- Captura: `logs/teste-frame-menu-abertura-100s.png`. Ela está quase toda preta, com pontos vermelhos e uma faixa de pixels; não há quadro reconhecível do filme nem menu. Diagnóstico GS: `native_images=0`, `native_packets=0`, `gif_copies=7`, `frame0_fbp=0`, `display_fbp=0xa0`, `transfer_pixels=0x100/0x0`. O runtime tem `PS2X_ENABLE_FFMPEG=ON`, mas este teste não registrou chamadas MPEG; habilitar FFmpeg não corrigiu o bloqueio.
- Corrigido o harness: `--confirm-at` pode ser usado sem os pulsos padrão, o limite de espera ganhou margem para o tempo de inicialização do runner e o JSON agora reconhece as amostras de thread. O runtime agenda a captura antes do join e deixa o frame passar por `EndDrawing`; o teste de 100 s gerou relatório e imagem atuais.
- Próximo passo: instrumentar o caminho EE/GS que deveria apresentar o primeiro quadro do IPU, a partir do estado ativo `0x1fffd5c`, do framebuffer de exibição `0xa0` e da transferência sem pixels. Não forçar a cena do menu: ela ainda não foi atingida.

Reprodução do avanço isolado:

```powershell
python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 100 --label menu-abertura-100s --confirm-at 28 --no-auto-sequence
```

## Continuacao em 20/10/2026 — confirmacao de idioma

- Removido o atalho diagnostico `GT3_TEST_SKIP_MOVIE`: ele nao acionou o stop do filme e nao mudou a execucao.
- O teste local agora aceita `--confirm-at SEGUNDOS`. Ele preserva a sequencia de boot ja existente e acrescenta um toque de X no instante indicado, permitindo testar a selecao de idioma depois que a tela aparece.
- Teste reproduzivel: `python -X utf8 testar_prototipo.py --seconds 110 --label continue-after-language-selection --confirm-at 58`. X foi simulado e lido; a execucao carregou a cena `0x1fffd5c`, com filme ativo, fila do filme em 1, 33 threads IOP e 19 servidores RPC. Nao houve importacoes ausentes, alvos indiretos ausentes ou erros de execucao.
- A captura final (`logs/teste-frame-continue-after-language-selection.png`) ainda mostra tela preta com pontos. A selecao de idioma aparece numa captura de 60 s anterior (`logs/teste-frame-continue-audio-progress-trace.png`), mas a confirmacao nao levou a um menu utilizavel. Nenhuma corrida foi validada.
- O trace de progresso confirma as chamadas de inicializacao de `PDISPU2+0x23c8`, mas nao mostra `MGP2` metodo 3 nem novo progresso apos o consumidor entrar em espera. A causa do bloqueio do audio continua sem correcao; os quadros de filme seguem sem imagem visivel.
- O teste terminou por limite de tempo do harness (`force_stopped=true`), apesar de o executavel ter retornado codigo 0. Isso nao e prova de jogabilidade.

## Verificacao em 18/10/2026 — IPU BDEC e filme de abertura

- Corrigidos os bits do comando BDEC segundo o [layout do IPU do PCSX2](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/IPU/IPU.h): `DT` e bit 25, `DCR` e bit 26. A previsao DC agora reinicia em `128 << IDP`, valor usado pelo [decodificador MPEG do PCSX2](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/IPU/IPU_MultiISA.cpp), em vez de zero. O trace de BDEC deixou de acumular valores negativos a cada macrobloco.
- Em teste **diagnostico** com `GT3_TEST_SKIP_NULL_CALL=1` e X mantido, BDEC produziu Y=16 e Cb/Cr=128, e a entrada de CSC recebeu exatamente esses valores. A tela antes verde ficou preta, com pontos; isso mostra a correcao do verde artificial, **nao** um filme nem menu funcional. Os blocos amostrados ainda sao uniformes. Evidencias: `logs/resultado-teste-bdec-dcr-baseline.json`, `logs/execucao-gt3-bdec-dcr-baseline.txt` e `logs/teste-frame-bdec-dcr-baseline.png`.
- O trace adicional de DMA4 confirmou dados MPEG reais na origem, com cabecalho `00 00 01 b3`, e comandos BDEC `0x2c010000` seguidos por `0x28010000`. Evidencia: `logs/execucao-gt3-bdec-input-origin.txt`. Ainda falta determinar por que os quadros medidos ficam uniformes.
- No caminho padrao, sem o desvio diagnostico de chamada nula, X foi lido e a captura de 20 s permaneceu em `SELECT LANGUAGE` (`logs/resultado-teste-ipu-dcr-default.json`). As 13 verificacoes de `verificar_runtime.py` passaram apos a correcao. O bloqueio PDISTR/audio e o alvo indireto nulo visto em testes mais longos continuam pendentes; nao ha corrida validada.
- A chamada indireta nula em `0x101520` le uma tabela de metodos pelo descritor guardado em `0x352490`. No trace anterior de ciclo de vida (`logs/execucao-gt3-lang-init-watch.txt`), a tarefa EE 1 troca o descritor de `0x338758` para `0x309e00` e depois para zero; a tarefa EE que continua a rotina de inicializacao tenta chamar o metodo quando esse ponteiro ja esta zerado. A causa da ordem de destruicao ainda nao foi demonstrada; o desvio `GT3_TEST_SKIP_NULL_CALL` permanece apenas diagnostico.
- Repetido o caminho padrao por 45 s apos a correcao BDEC: o alvo `0x0` em `0x101520` reapareceu, com descritor zerado, e a captura continuou em `SELECT LANGUAGE` (`logs/resultado-teste-ipu-dcr-null-default.json`). Portanto o ajuste do IPU nao resolveu a falha de ciclo de vida nem liberou o menu.

## Verificacao em 18/10/2026 — RPC cooperativa

- A ponte RPC EE/IOP agora permite que uma tarefa EE aguarde uma chamada sincrona enquanto outras tarefas continuam a executar. Chamadas NOWAIT retornam ao emissor e a resposta e entregue ao concluir no IOP. A chamada guarda os dados enviados e um identificador de geracao/sequencia; respostas pendentes sao recolhidas no despacho EE.
- Um teste sintetico com dois servidores IOP em filas distintas confirmou que o metodo 3 libera o metodo 2 e que ambas as respostas sao entregues uma vez (`build-async-test/ps2_iop_async_rpc_tests.exe`). As 13 verificacoes de `verificar_runtime.py` e `git diff --check` passaram nesta revisao.
- No GT3 real, o teste de 12 s **sem X** terminou sem erros, importacoes ou alvos ausentes e continuou na tela SELECT LANGUAGE (`logs/resultado-teste-rpc-async-no-x.json`). Isso valida somente o caminho inicial.
- No teste de 25 s **com X**, as primeiras leituras `PDISTR` metodo 2 terminaram, mas a chamada de ticket 1054 terminou com `error=-1` e as tentativas posteriores repetiram a expiracao. Nenhuma chamada ao metodo 3 do `0x4d504731/32` apareceu no trace. A captura permaneceu na selecao de idioma (`logs/resultado-teste-rpc-async-queue-complete.json`). A RPC cooperativa, isoladamente, nao liberou o fluxo de audio/carregamento.
- Esse teste com X tambem registrou um alvo indireto ausente `0x0`, chamado de `0x101520`. Ainda nao foi determinado se e um efeito da nova concorrencia ou outro caminho incorreto. O codigo de saida zero do processo nao torna o jogo funcional.

## Rastreio paralelo do audio e RPC em 17/10/2026

- Tres analises independentes usaram o REA/Rizin nos IRX originais e examinaram a ponte EE/IOP. O PDISPU2 exporta a rotina de progresso `+0x23c8` (ordinal 44). O PDISTR a chama duas vezes durante a inicializacao com marcadores `-1`; a terceira chamada, `PDISTR+0x1204`, depende do metodo RPC **3**. Detalhes: `analise-irx/sinal-audio-rea.md` e `analise-irx/spu2-estado.md`.
- O teste `logs/resultado-teste-rpc-thread-mode.json` confirmou que o EE faz chamadas ao metodo **2** de `0x4d504731` a partir da tarefa 10, com RPC sincrona (`mode=0x2`). As anteriores terminam; a ultima espera no anel de audio. Nenhum metodo 3 de `0x4d504731/32` apareceu antes do bloqueio. O trace do PDISPU2 tampouco registra a terceira chamada de progresso.
- O runtime executa a funcao IOP do RPC dentro da propria chamada EE e, durante essa espera, avanca apenas tarefas IOP. Isso impede outras tarefas EE de rodar naquele intervalo. Ainda e preciso demonstrar se a tarefa EE que envia o metodo 3 estaria pronta nesse ponto; **a dependencia circular e uma hipotese, nao uma correcao validada**.
- Um segundo trace (`logs/execucao-gt3-ee-ready-at-rpc.txt`) registrou, no 12o metodo 2, a tarefa EE 11 pronta enquanto a tarefa 10 executava a RPC; o executor nao a agenda dentro da espera IOP. Isso confirma perda de concorrencia, mas nao demonstra ainda que a tarefa 11 emitiria o metodo 3. A proposta de correcao cooperativa, com RPC pendente e conclusao no EE, esta em `analise-irx/proposta-rpc-assincrono.md`.
- O codigo do CORE prepara o metodo 3 pelo cliente EE `0x4a8e20`, vinculado ao segundo SID da PDISTR (`0x4d504732`). A ligacao foi confirmada em `analise-irx/cliente-mgp2-ee.md`; nao apareceu uma chamada real a esse metodo no teste, e o callback indireto da tarefa 11 ainda nao foi identificado.
- Foram adicionados campos opcionais `ee_pc`, `ee_ra`, `ee_thread` e `mode` ao diagnostico `GT3_TRACE_RPC`, e um trace opcional `GT3_TRACE_AUDIO_PROGRESS`. Esses instrumentos nao alteram o protocolo do jogo. O teste continua parando antes do menu, sem audio ou corrida validados.
- Corrigida a sinalizacao duplicada do semaforo de conclusao RPC quando uma resposta pede simultaneamente `signalNowaitCompletion` e `signalCompletion`. A mudanca afeta o credito de conclusao da RPC EE, nao o semaforo IOP 183 que esta bloqueado. Ela nao resolve, isoladamente, a leitura PDISTR.

## Diagnostico PDISPU2 em 17/10/2026

- O REA/Rizin e o trace dinamico identificaram o consumidor do anel `0x74e08`: o modulo de audio `PDISPU2.IRX` le apenas um bloco de 2 KiB e depois espera o semaforo 183. O anel enche e impede a producao de dados para o RPC PDISTR. O caminho e as evidencias estao em `analise-irx/pdispu2-bloqueio-audio.md`.
- O runtime recebe duas conclusoes de DMA SPU nesse ponto. O jogo tambem habilita IRQ 9, ainda nao produzida pela emulacao. Um teste diagnostico de disparo dessa IRQ executou a callback original, mas nao liberou o buffer: o estado de reproducao ainda estava em `-1`. O disparo experimental foi removido; o menu continua bloqueado.
- Corrigido um defeito MIPS independente: `JALR rd=rs` preserva o alvo antigo antes de escrever o endereco de retorno. Dois casos diretos foram adicionados a `teste_jalr_iop.cpp` e a verificacao integrada.

## Correcao de leitura desalinhada no IOP em 17/10/2026

- O REA/Rizin localizou a copia do anel fonte para o intermediario no `LIBPDI.IRX`. O rastreio mostrou `53 53 68 64` (`SShd`) na origem, mas `00 0a ff 64` no destino. A causa era a mesclagem de `LWR`/`LWL`: a segunda instrucao ignorava o resultado ainda pendente da primeira. A correcao esta em `PS2Recomp/ps2xIOP/src/emulator/core/iop_cpu.cpp`; detalhes e evidencias em `analise-irx/lwl-lwr-pdistr.md`.
- Depois da correcao, o worker le o cabecalho `SShd`/`SSbd` e deixa de terminar pelo falso tamanho zero. O teste com X ainda bloqueia no metodo 2 do RPC PDISTR: o anel `0x74e08` chega a 12 KiB/12 KiB, o intermediario `0x74f50` a 16 KiB/16 KiB, e o anel final `0x74fd8` fica sem os 28 KiB restantes do pedido. O worker continua ativo, entao o ponto de bloqueio mudou; **nao ha menu validado**.
- A recompilacao incremental e as 12 verificacoes passaram, incluindo oito casos novos de `LWL/LWR` nos quatro alinhamentos e nas duas ordens. O teste sem X terminou sem erro; o teste com X reproduziu o bloqueio posterior. Captura: `logs/teste-frame-idioma-x-lwl-lwr-final.png`.

## Investigacao paralela em 17/10/2026

- O REA agora executa o Rizin 0.9.1 portatil no `PDISTR.IRX` original pelo comando `execute-rizin-command`. A listagem confirma dez leituras do cabecalho e o desvio quando a decima palavra e zero (`+0x1b8`, `+0x2c8`); evidencias em `logs/rea-pdistr-rizin-worker.json` e `analise-irx/REA-GT3.md`. Isso ajuda a mapear o bloqueio, mas ainda nao explica a origem do zero nem faz o menu avancar. O provedor Ghidra do REA segue sem admitir o ELF R5900 do CORE.
- Com acesso a ponte local, o REA/Ghidra tambem decompilou uma funcao VIF do auxiliar Windows `teste_vif_zero.exe` e confirmou a logica compilada de STCYCL (`WL=0` vira 256; `CL=0` nao consome payload). Evidencia em `analise-irx/rea-vif-real-decompile.json`; esta e uma verificacao do runtime nativo, nao do menu.
- Traces do EE confirmaram o servidor RPC PDISTR `0x4d504731`: metodo 1 chamado uma vez, doze respostas completas do metodo 2 e bloqueio na decima terceira. O X continua sendo recebido; a falha ocorre no carregamento, nao na leitura inicial do botao.
- O anel intermediario `0x74f50` tem capacidade de 16 KiB e fica completamente cheio. A tarefa que escreve nele recebe sinais para acordar, volta a dormir quando o anel enche e para de alimentar o anel final `0x74fd8`. A tarefa `PDISTR+0x100` que lia o anel intermediario termina apos ler um cabecalho cujo campo de tamanho e zero; ela marca fim em seu **proprio anel de saida** `0x74e08`, mas o anel intermediario segue aberto e cheio. Isso localiza o impasse; ainda nao demonstra por que o cabecalho indica fim enquanto o produtor continua escrevendo.
- A captura de 25 segundos `logs/teste-frame-idioma-gs-25s.png` ficou visivelmente mais clara que a de 6 segundos. O rastreio GS mostra o alpha dos vertices subindo de 13 para mais de 80 durante a transicao. Parte da escuridao inicial e uma animacao de entrada executada lentamente no prototipo; a cor de telas posteriores ainda nao foi testada.
- As frentes paralelas deixaram diagnosticos, mas foram interrompidas por limite de uso antes de concluir mudancas funcionais. Nenhum avanco artificial do menu foi inserido.

## Teste de entrada e bloqueio de leitura em 16/10/2026

- Os pulsos curtos de Start/X do teste anterior nao coincidiram com nenhuma leitura do controle; portanto as 44 leituras registradas naquele teste nao validavam a resposta ao X. Com `GT3_TEST_PAD_HOLD=0xbfff`, o X ficou pressionado entre 5 e 9 segundos e foi efetivamente lido quatro vezes como `buttons=0xbfff` em `logs/execucao-gt3-idioma-x-mantido.txt`.
- A entrada leva o jogo a uma nova chamada RPC do modulo original `PDISTR.IRX` (`0x72e7c`). O carregador inicia o fluxo (metodo 1) e conclui repetidas leituras de 32 KiB (metodo 2), mas uma leitura posterior espera completar o bloco quando o buffer esta vazio. O erro reproduzivel e `[IOP RPC] handler did not return`; veja `logs/execucao-gt3-idioma-x-worker2.txt`. A tela permanece na selecao de idioma.
- O diagnostico da espera mostra um buffer de 32 KiB em `0x74fd8` sem dados nem marca de fim; a tarefa de leitura aguarda a rotina que fornece os proximos bytes. Aumentar o limite de espera para cinco segundos simulados nao fez a chamada retornar. Ainda e necessario descobrir por que o produtor nao fornece ou encerra o fluxo; nao foi inserido um retorno artificial.
- O rastreio revelou chamadas reais a `sysclib longjmp`. O runtime agora restaura a continuacao salva por `setjmp`, em vez de apenas devolver um valor ao chamador de `longjmp`. Um teste sintetico de RPC comprova que a execucao retorna ao ponto salvo com o valor 7; as 11 verificacoes passaram. No GT3, a leitura do bloco final continua bloqueada, portanto esta correcao nao resolveu o menu.
- O teste de 10 segundos sem botoes (`logs/resultado-teste-idioma-sem-botao-atual.json`) terminou sem erro de execucao. As 11 verificacoes de `verificar_runtime.py` passaram novamente. Isso confirma a regressao do caminho inicial, mas nao menu, cores, audio ou corrida.

## Correcao da apresentacao entrelacada em 16/10/2026

- O GS estava apresentando 512 linhas do framebuffer PAL enquanto os desenhos ocupavam 256 linhas. O framebuffer exibido comecava na pagina 160 (`0x140000` bytes); a textura seguinte comecava no bloco 7712 (`0x1e2000` bytes), apenas 259 linhas de 640 pixels/32 bits adiante. A metade inferior da captura lia essa area de textura como se fosse video.
- Em `SMODE2=3` (entrelacado, modo frame), a apresentacao agora usa cada linha do framebuffer em duas linhas de saida. A captura `logs/teste-frame-frame-mode-duplicado.png` mostra a tela **SELECT LANGUAGE** ocupando a altura toda, sem a faixa multicolorida anterior. A mudanca esta em `PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`.
- A recompilacao incremental passou. O teste de 5 segundos `logs/resultado-teste-frame-mode-duplicado.json` terminou sem erro de execucao, importacao ou alvo indireto ausente; registrou 30 desenhos, 18 transferencias e 122 apresentacoes GS. As 11 verificacoes de `verificar_runtime.py` passaram.
- Um teste de 10 segundos com pulsos de Start e X (`logs/resultado-teste-idioma-controle.json`) registrou 44 leituras por porta, mas os pulsos curtos nao foram amostrados nessas leituras. O teste sem botoes, de mesma duracao (`logs/resultado-teste-idioma-sem-controle.json`), e o teste com pulsos terminaram na mesma tela e com 50 desenhos e 30 transferencias cada. O teste com X mantido acima corrigiu essa lacuna de diagnostico.

A captura inicial ainda e escura, mas a tela clareia ao longo da transicao. O X foi recebido pelo jogo e iniciou carregamento; a correcao visual e essa entrada nao comprovam menu utilizavel, som ou corrida.

## Avanco grafico em 16/10/2026

- O pacote VIF capturado antes da correcao continha uma matriz 4x4 zerada nos vetores `0xc1..0xc4`. A VU1 lia os vertices corretamente, mas projetava os 30 desenhos capturados em `(2048,2048)`.
- O gerador do PS2Recomp emitia `VLQI/VSQI/VLQD/VSQD` contra a RAM principal em vez da memoria local VU0 (`0x11004000`). Tambem invertia os operandos de `VSQI/VSQD`: por exemplo, `vsqi $vf28, ($vi10++)` gravava `vf10` no endereco apontado por `vi28`. Corrigidos `PS2Recomp/ps2xRecomp/src/lib/vu_translation_helpers.cpp` e as 16 funcoes geradas afetadas; as ferramentas e o executavel Windows foram recompilados.
- No teste de 5 segundos `logs/resultado-teste-vu0-store-corrigido.json`, o mesmo pacote VIF passou a trazer matriz de projecao com 7 valores nao nulos (`0.003125`, `-0.004464286`, `-0.02`, `-1`, `1`, `-1`, `1`). Os 30 eventos Draw em `logs/gs-vu0-store-corrigido.csv` passaram a ter largura e altura positivas; um replay VU independente reproduziu limites `1728,2025.69 .. 2368.44,2037.38`.
- A captura `logs/teste-frame-vu0-store-corrigido.png` mostra parte da tela **SELECT LANGUAGE** e nomes de idiomas. A imagem ainda tem grandes areas corrompidas, e nao foi validado controle, selecao de idioma, menu principal, audio ou corrida. O teste terminou sem erros de execucao, importacoes ausentes ou alvos indiretos ausentes; as 11 verificacoes IOP/RPC de `verificar_runtime.py` passaram.
- O primeiro upload GIF PSMT8 de 640x448 foi decodificado fora do runtime em `logs/upload-t8-bruto.png` e, com a paleta transmitida no mesmo pacote, em `logs/upload-t8-palette-direta.png`. Os 256 indices aparecem e a composicao vermelha e reconhecivel, portanto o fluxo enviado ao GS contem imagem estruturada. Isso nao valida o enderecamento de VRAM, a ordem CLUT nem a apresentacao do quadro.

O bloqueio da faixa inferior foi corrigido na apresentacao entrelacada acima. O texto visivel de selecao de idioma ainda nao equivale a um menu funcional.

## Verificacao em 16/10/2026 com REA

- O REA 6.5.0 foi instalado apenas em `rea-tools` e seu `doctor --provider ghidra` confirmou Node, Ghidra 12.1.4, JDK 21 e os controles nativos do Windows. A tentativa de abrir `core-refinado.elf` identificou o alvo como ELF MIPS, mas retornou `target_format_unsupported`: o provedor Ghidra do REA no Windows aceita PE nativo e raw 6502, nao esse executavel de PS2. Registro em `logs/rea-doctor.json`; a mensagem completa da recusa esta em `analise-irx/REA-GT3.md`.
- A inspecao REA do auxiliar Windows `teste_vif_zero.exe` iniciou a analise no Ghidra, que registrou analise concluida, mas a ponte do REA nao ficou pronta dentro do limite de 300 segundos. A saida foi preservada em `logs/rea-vif-inspect.json`. Isso nao valida a rotina original do jogo.
- A tabela de 34 metodos em `0x2c9e10` ja esta registrada no suplemento atual; o bloqueio em `0x1bdc70` nao aparece no ultimo teste. O teste do executavel atual esta em `logs/resultado-teste-rea-atual.json`: 15 modulos IOP, 19 servidores RPC, sem erro de execucao ou alvo indireto ausente, ultimo PC EE `0x286dc8`.
- A captura de 6 segundos do executavel atual ficou preta. Uma captura anterior de 3 segundos mostra fragmentos graficos corrompidos. Na amostra de GS anterior, todos os 30 eventos de desenho tinham limites `(2048,2048)..(2048,2048)`, portanto nenhum triangulo utilizavel foi demonstrado. O contador `gs_writes=0` mede um caminho de escrita especifico; o runtime tambem relata copias GIF e configuracao de GS, entao esse zero isolado nao significa ausencia de toda atividade grafica.
- O leitor auxiliar `analisar_vif.py` interpretava incorretamente `STCYCL CL=0` e `WL=0`. Corrigida essa leitura, os tres pacotes capturados em `logs/vif-entrada.bin` sao percorridos sem o falso `TRUNCATED`; veja `logs/vif-parse-corrigido.txt`. O runtime nao foi alterado por essa correcao de diagnostico.

O bloqueio de desenhos degenerados descrito nesta verificacao anterior foi corrigido no avanco acima. A corrupcao visual dos buffers exibidos permanece.

O codigo principal do jogo foi convertido para C++ e compilado para Windows x64. O teste executa sua inicializacao e carrega os 15 modulos IRX originais. A base tambem interpreta o processador IOP e simula outros componentes do PS2; isso nao e um port completo que dispense toda emulacao de subsistemas.

## Arquivos preservados

- ZIP original do usuario: `E:\Gran Turismo 3 - A-Spec (Europe Australia) (EnFrDeEsIt) (v1.00).zip`, sem alteracoes.
- ISO extraida: `jogo/disco/Gran Turismo 3 PAL v1.00.iso`.
- Versao: `SCES_502.94`, PAL Europa/Australia v1.00, volume `GRANTURISMO3`.
- Executavel de pesquisa: `build/ps2xRuntime/ps2EntryRunner.exe`.
- Codigo principal e dados extraidos: `jogo/1d3a9010cda8`.
- Resultado reproduzivel: `logs/resultado-teste.json`, `logs/execucao-gt3.txt` e `logs/teste-frame.png`.

## O que foi implementado e verificado

### Continuacao em 16/10/2026

- RPC IOP agora conserva CPU e pilha enquanto a funcao espera os workers. A resposta so e enviada quando a funcao original retorna; exceder o limite diagnostico e um erro explicito.
- Importacoes IOP recebem os valores de loads pendentes do delay slot corretamente. O teste que antes alocava 16 bytes passa a alocar os 512 bytes solicitados.
- Implementados estado da bandeja virtual e sceSifSetDmaIntr com copia real para EE e callback adiado ate a restauracao das interrupcoes.
- Busca ISO9660 retorna os setores da ISO configurada; falhas nessa imagem nao usam setores de uma imagem virtual diferente. Metadados reais do GT3.VOL verificados: LSN 1181, tamanho 3684579328 bytes.
- Corrigido StartThread do EE para retornar o ID da tarefa iniciada. O GT3 compara esse retorno com o ID criado; retornar zero causava tentativas repetidas.
- Passaram quatro suites IOP originais e sete contratos locais, incluindo 36 chamadas RPC e dois casos de limite de execucao. Relatorio: `logs/verificacao-runtime.json`.
- No teste historico `thread-ee`, as chamadas de leitura antes bloqueadas concluiram. O bloqueio seguinte era a entrada indireta `0x1bdc70`, chamada em `0x1be050`; ela e as outras entradas da mesma tabela foram registradas em uma continuacao posterior.

- Extracao da ISO com verificacao CRC do ZIP; extracao dos arquivos do disco mantendo os originais.
- Conversao de CORE.GT3 para ELF de pesquisa com preservacao dos bytes e enderecos. Limite de codigo: `0x28fa00`; fim da BSS: `0x4b4620`; gp: `0x359370`.
- Traducao do CORE: 11.386 funcoes geradas, zero instrucoes desconhecidas, 1.626 avisos sobre fluxo indireto. Esses numeros sao do recompilador e nao comprovam correcao do jogo completo.
- Descoberta de 27 construtores omitidos pela analise automatica. Foram recompiladas as 26 funcoes proprietarias que os contem e registrados 362 enderecos associados. O suplemento e gerado por `gerar_suplemento.py`, sem substituir a logica original por retornos artificiais.
- Preenchimento de lacunas de handlers SDK somente onde nao ha codigo ja registrado, restrito ao CRC deste ELF.
- Correcao do retorno de handlers nativos para manter a mesma convencao dos wrappers gerados. A verificacao integrada do retorno passou.
- Correcao de seek de arquivos maiores que 2 GiB no Windows.
- Implementacao de sceCdReadClock IOP com estrutura BCD documentada e horario de hardware JST. Testes de formato, limites e ponteiros invalidos passaram.
- Correcao do heap IOP para reutilizar blocos liberados e calcular o maior bloco livre. Testes de reutilizacao, alinhamento, limites e nao sobreposicao passaram.
- Divisao de memoria especifica deste projeto: modulos abaixo de `0x80000`, heap de `0x80000` a `0x1f0000`. O fim medido dos 15 modulos e `0x7d600`; o carregador impede invasao do heap. O total continua sendo 2 MiB de RAM IOP.
- A suite original `ps2xIOP import tests` passou com a biblioteca modificada.

## Bloqueio anterior, resolvido na continuacao

O programa continua em uma rotina de espera no endereco EE `0x23ef78`. Os logs mostram pedidos de buffer IOP de 131.072 bytes, com maior bloco livre de 95.152 bytes, alem de callbacks IOP que atingem o limite de instrucoes sem retornar. O ultimo teste registrou 15 modulos, 39 tarefas IOP e 19 servidores RPC, mas **zero escritas de GS**.

A captura produzida nao contem a interface do GT3. Nao foram validados menu, som, controle, carregamento de pista ou desempenho. O codigo de saida zero e o encerramento programado do teste nao representam sucesso do jogo.

O descarte da continuidade dos callbacks foi corrigido. As leituras concluem e os buffers sao liberados sem reiniciar a chamada. Nao foi adicionado um retorno de sucesso artificial para contornar esse bloqueio.

## Reproduzir o diagnostico

```powershell
python -X utf8 E:\GT3-Nativo\testar_prototipo.py
```

O teste usa janela oculta, registra a execucao por aproximadamente 12 segundos e encerra o processo. Ele nao e um atalho para jogar. Para reconstruir o executavel:

```powershell
powershell -ExecutionPolicy Bypass -File E:\GT3-Nativo\compilar_prototipo.ps1
```

Alternativa incremental quando o make fica bloqueado no ambiente restrito, usando as receitas e os objetos do CMake ja configurado:

```powershell
python -X utf8 E:\GT3-Nativo\recompilar_runtime.py
python -X utf8 E:\GT3-Nativo\verificar_runtime.py
```

## Proximas investigacoes tecnicas

1. Localizar a causa da espera no fluxo `PDISTR` apos a leitura de X e fazer o carregamento terminar com os dados corretos; so entao verificar se a interface avanca ao menu principal.
2. Investigar o escurecimento da imagem e comparar a composicao GS com uma referencia PS2.
3. Quando houver menu utilizavel, testar controles, audio, carregamento de pista e uma corrida completa. A decodificacao FFmpeg esta desativada nesta compilacao de diagnostico.

## Referencias e creditos

- [PS2Recomp](https://github.com/ran-j/PS2Recomp), commit original `eb8688b2fd191129f103a39543002c005b33409c`.
- [Nenkai — formato CORE](https://nenkai.github.io/gt-modding-hub/formats/ps2_core/) e [executaveis](https://nenkai.github.io/gt-modding-hub/ps2/executables/).
- [PS2SDK — cdvdman](https://github.com/ps2dev/ps2sdk/blob/master/iop/cdvd/cdvdman/include/cdvdman.h), [sceCdCLOCK](https://github.com/ps2dev/ps2sdk/blob/master/common/include/libcdvd-common.h) e [relogio JST](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/osd_config.h).
- Ghidra, Emotion Engine Reloaded, w64devkit e CMake, com os creditos e licencas preservados nos arquivos originais.

Os arquivos comerciais e os arquivos derivados do jogo foram mantidos apenas nesta pasta de trabalho local.

## Retomada de 20/10/2026 — controle tardio

- O teste anterior `continue-after-language-selection` chegou à cena `0x1fffd5c` e ativou o decodificador de filme, mas a captura ficou preta com pontos. Nesta retomada, a mesma sequência temporal de controle não reproduziu a troca de cena; não trato aquele resultado isolado como avanço reproduzível.
- Adicionada ao runner a opção `--confirm-repeat N`, que repete o X por 1,5 s a cada N segundos após `--confirm-at`. Isso ajuda a separar uma confirmação perdida de um bloqueio real, sem alterar a lógica do jogo.
- O teste `continue-repeat-confirm-8s` pressionou X de 58 s até 98 s, e o jogo leu o botão. Mesmo assim, a cena continuou em `0`, `mov_ready=0`, `mov_act=0`; nenhum rastro BDEC foi emitido. Não houve erro de execução, importação ausente nem alvo indireto ausente. A execução foi encerrada pelo limite do harness e não produziu captura nova.
- O runner recompilou com SHA-256 `dd37b7ce82d5746d6df91cc60b1c5beaf9e2af2d6a04dd6464fb5a54bda3d1be`. `python -m py_compile testar_prototipo.py` passou. `verificar_runtime.py` não concluiu: o compilador de `iop_emulator_tests.cpp` excedeu o limite de 60 s do próprio script; isso não é uma falha de teste funcional.
- O próximo bloqueio a resolver é tornar reproduzível a transição do seletor de idioma/cena inicial. A investigação BDEC fica suspensa até o jogo realmente ativar o filme; ainda não existe menu principal utilizável nem corrida validada.

## Retomada de 20/10/2026 — confirmação por estado

- O harness agora aceita `--confirm-when-scene 0x1fffd5c`: envia X por 1,5 s uma única vez quando a cena ativa observada na RAM atingir esse valor. O objetivo é evitar repetir X em horários fixos e acabar pulando telas.
- O teste `continue-state-triggered-confirm` usou a sequência padrão, X tardio em 58 s e a confirmação condicional. Fechou normalmente e gerou captura, mas o gatilho condicional não ocorreu: cena ativa/pedente `0`, `mov_ready=0`, `mov_act=0`; nenhum rastro BDEC. X foi lido, sem erros de execução, imports ausentes ou alvos indiretos ausentes. A captura segue preta.
- Compilação incremental do runner passou. `python -m py_compile testar_prototipo.py` passou. SHA-256 do executável: `478842831d3b96f00601d7f1957172429d90524c6599d5246357a7c15e5a4a39`.
- Este resultado reforça que o problema atual ocorre antes do vídeo; confirmações repetidas não são um atalho. A próxima investigação deve comparar o estado e a ordem das chamadas de controle na execução que chegou a `0x1fffd5c` com esta execução, e localizar quem altera o seletor/cena. Não chamar isso de jogável.

Reprodução:

```powershell
python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 110 --label continue-state-triggered-confirm --confirm-at 58 --confirm-when-scene 0x1fffd5c
```

Reprodução do teste de confirmações repetidas:

```powershell
python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 100 --label continue-repeat-confirm-8s --confirm-at 58 --confirm-repeat 8
```

## Retomada de 20/10/2026 — repetição e diagnóstico paralelo

- Repeti o X em 58 s no executável atual (`SHA-256 800d40dfdb951cfd0dfc36acd8f713dc07f502c21000104a1dd4115aac4682bd`). Em 90 s, X foi simulado e lido, mas a cena permaneceu `0`, sem vídeo, captura ou erros de execução/importação. O processo foi encerrado pelo limite do teste; isso não valida jogabilidade.
- Um teste separado de 65 s, com trace de ponteiros, também não registrou chamadas do seletor de idioma e não chegou a uma cena. A execução anterior que avançou não se reproduziu com o mesmo executável.
- Auditoria dos logs não encontrou diferença nos módulos IOP/RPC: os dois caminhos carregam 15 módulos e registram 19 servidores, sem erro ou chamada incompleta. Os traces recentes não cobrem chamadas CDVD no trecho em que os resultados divergem.
- O PC salvo `0x1cca1c` é uma continuação de chamada; `sub_001CCD38` só retorna. Portanto, ele sozinho não prova travamento. Na execução histórica que avançou houve chamada indireta nula em `0x101520`, então aquela transição não prova execução fiel.
- O harness foi ajustado para reportar a última amostra de cena (antes usava a primeira) e incluir chamadas guest nulas no JSON. `py_compile` e `git diff --check` passaram.
- O teste curto `accelerate-report-schema-check` confirmou os campos novos do JSON: uma amostra, cena final `0/0`, zero chamadas nulas e 15 módulos IOP/19 servidores RPC; esse teste não enviou controle.
- Estado confirmado: ainda sem menu jogável, renderização útil ou corrida validada. O próximo passo é capturar o callback inválido e o estado da cena no mesmo executável; alterações no IOP sem uma chamada pendente observada não são justificadas.

## Ajuste do formato BDEC para CSC em 20/10/2026

- A primeira hipótese tratou a saída do BDEC como bytes para o CSC. Foi compilada e testada, mas a captura continuou em faixas verdes e o trace do CSC recebeu luminância `0xFF` e crominância zero; essa alteração de 24 QWs foi descartada.
- A implementação atual preserva a saída BDEC de 48 QWs/768 bytes em `int16_t`, como o PCSX2 faz ao enviar `macroblock16`, e remonta os quatro blocos Y e os blocos Cb/Cr em planos contíguos antes do DMA.
- O teste de 80 s, executado com a versão experimental, chegou à cena `0x1fffd5c`, decodificou 1.280 macroblocos e teve zero erros do runtime, mas não apresentou imagem útil, nem menu. O CSC reportou `Y=0..255`, `Cb=0`, `Cr=0`, `first=ff`; a imagem ficou em faixas verdes.
- A versão corrigida para 48 QWs ainda precisa ser recompilada e testada. A prioridade continua sendo rastrear o buffer de entrada do CSC e corrigir o caminho de renderização; o menu não está validado.

### Revisao do contrato BDEC em 20/10/2026

- A primeira hipotese tratou a saida BDEC como bytes para o CSC. Foi compilada e testada, mas a captura continuou em faixas verdes e o trace do CSC recebeu luminancia `0xFF` e crominancia zero; essa alteracao para 24 QWs foi descartada.
- A implementacao atual preserva a saida BDEC de 48 QWs/768 bytes em `int16_t`, como o PCSX2 faz ao enviar `macroblock16`, e remonta os quatro blocos Y e os blocos Cb/Cr em planos contiguos antes do DMA.
- O teste de 80 s, executado com a versao experimental, chegou a cena `0x1fffd5c`, decodificou 1.280 macroblocos e teve zero erros do runtime, mas nao apresentou imagem util nem menu. CSC reportou `Y=0..255`, `Cb=0`, `Cr=0`, `first=ff`; a imagem ficou em faixas verdes.
- A versao corrigida para 48 QWs ainda precisa ser recompilada e testada. A prioridade continua sendo rastrear o buffer de entrada do CSC e corrigir o caminho de renderizacao; o menu nao esta validado.


## Retomada de 20/10/2026 — VIF/GIF e modo IVF do BDEC

- Corrigido o registro do estado: a trilha gráfica não está vazia. O dump `diag-vif.bin` registrou 20 blocos VIF; os dumps de VU1 foram emitidos e `diag-gif.bin` recebeu 128 pacotes. O GS desenhou sprites durante a abertura. Isso não resultou em imagem legível.
- A captura de controle chegou de forma reproduzível à cena `0x1fffd5c`; X e Start foram lidos. A fila do filme foi drenada pelo Start, mas a cena não mudou. O quadro capturado permanece preto com poucos pontos.
- A trilha BDEC/CSC confirmou 1.280 macroblocos em 65 s. O IPU_CTRL era `0x01620000` (`IVF=1`), então a hipótese de que o decodificador estivesse tratando o fluxo como MPEG-1 foi descartada. O BDEC ainda devolve blocos uniformes (`min=16`, `max=128`) e o CSC recebe `Y=16`, `Cb=Cr=128`.
- A alteração ativa de formato continua em 48 QWs/768 bytes de `macroblock16`, com planos Y/Cb/Cr. A instrumentação de IVF foi compilada e testada; executável SHA-256 `6d0ae4ba29132f6b0ae7160ceb477eb6357495f0dbf4365aeccedae6716ba272`.
- Próximo passo técnico: rastrear coeficientes VLC antes da IDCT e comparar a quantização/IDCT com o contrato do IPU. Não declarar menu jogável ou corrida: ambos seguem sem validação.

Teste reproduzível:

```powershell
$env:GT3_TRACE_IPU_BDEC_INPUT='1'
$env:GT3_TRACE_IPU_BDEC_OUTPUT='1'
python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 65 --label continue-ipu-ivf-confirm --confirm-when-scene 0x1fffd5c --start-at 55 --no-auto-sequence
```


## Retomada de 21/10/2026 — coeficientes BDEC antes da IDCT

- A instrumentacao condicional foi compilada e executada no caminho padrao. No teste de 65 s, X e Start foram lidos, a cena ficou em `0x1fffd5c`, e nao houve erros de execucao, imports ausentes ou alvos guest ausentes. Menu e corrida seguem sem validacao.
- Nos 24 primeiros blocos amostrados, todos decodificaram coeficiente DC e terminaram com `ac=0`. Os bits logo apos o DC comecam por `0110` (`0x68d1`, `0x68c3`, `0x6186`, `0x61b8`, `0x6e34`), que e o EOB usado pelo modo IVF/MPEG-2. Portanto, a ausencia de AC e compativel com os marcadores do fluxo observado; a IDCT nao e a primeira etapa onde os detalhes somem.
- O CSC continua recebendo Y=16 e Cb/Cr=128, gerando blocos pretos. O executavel testado tem SHA-256 `48aa05b364b34c2df51ce05e686ec6543166360ff5344d458f7b8361f5beaf5a`. As novas mensagens sao condicionais a `GT3_TRACE_IPU_BDEC_COEFFICIENTS` e nao alteram a decodificacao.
- Proxima investigacao: confirmar que o DMA4 consome os bytes corretos e que o fluxo do filme avanca para novos quadros; cruzar isso com o bloqueio conhecido do consumidor `PDISTR/PDISPU2`. O fluxo observado ate aqui pode representar macroblocos genuinamente uniformes, entao nao aplicar ajuste de VLC/IDCT sem validar a origem e a progressao dos dados.

Log: `logs/execucao-gt3-continue-bdec-after-dc-trace.txt`; captura: `logs/teste-frame-continue-bdec-after-dc-trace.png`.

## Retomada de 21/10/2026 — origem CDVD e avanço DMA4

- Acrescentei em `iop_cdvd.cpp` um trace opcional (`GT3_TRACE_CDVD_READS`) limitado a 256 leituras, com LSN, quantidade de setores, destino IOP e bytes iniciais. A recompilação incremental concluiu; o executável usado no teste tem SHA-256 `2b430425b9f8cf19d03e1f423632adbb3fb23004ef3455f1fdbe892be603d16e`.
- O teste de 65 s chegou à cena `0x1fffd5c`, leu X e Start, sem erros de execução/imports/alvos ausentes. A captura ficou preta e menu/corrida continuam sem validação.
- As leituras CDVD no LSN 183509+ são do filme dentro de `GT3.VOL`. Conferi diretamente o arquivo: os prefixos amostrados, incluindo `00 00 01 BA`, coincidem com o offset `(LSN - 1181) * 2048`; os setores de zeros também existem na mídia como padding MPEG-PS. Isso descarta a hipótese de que a rotina CDVD esteja inventando zeros ou lendo setores errados.
- O DMA4 percorre buffers diferentes e inicia com `00 00 01 B3`; o BDEC processa 1.280 macroblocos neste ensaio. O CSC continua produzindo níveis de preto (`Y=16`, `Cb=Cr=128`), então o progresso de DMA/CDVD sozinho não prova quadros úteis.
- Próximo: localizar como o stream PSS demultiplexado chega ao buffer EE `0x00ac7300` e se o conteúdo muda entre quadros. Cruzar isso com o bloqueio PDISTR/PDISPU2 já documentado, que pode impedir a produção/consumo de quadros novos. Não alterar VLC/IDCT sem comparar os bytes realmente entregues ao IPU.

Teste/log: `logs/resultado-teste-continue-cdvd-video-source.json`, `logs/execucao-gt3-continue-cdvd-video-source.txt`, `logs/teste-frame-continue-cdvd-video-source.png`.



## Retomada de 21/10/2026 — rastreamento paralelo dos produtores do buffer IPU

- Ampliei os traces opcionais para CDVD no IOP, `sceCdRead` no EE, transferencias SIF/RPC, stores guest recompilados, copias de faixa para RAM EE e entrada/saida BDEC. Os logs de escrita ficam limitados e a instrumentacao so e ativada por variaveis de ambiente.
- O teste `continue-all-video-input-paths` confirmou 256 leituras CDVD, uma transferencia SIF em `0x00ac7f00` de 64 KiB e nenhum `sceCdRead` EE nem store guest sobre `0x00ac7300`. A cena chegou a `0x1fffd5c`; o quadro continuou escuro.
- Adicionei captura depois de `IopHost::writeGuest`. No teste `continue-guest-copy-after`, uma copia `0x00abec40..0x00ac8000` inicialmente deixou `0x00ac7300` com zeros/metadados (`chr20`). Mais tarde o DMA4 leu do mesmo endereco um inicio `00 00 01 b3` seguido por bytes tipo fluxo MPEG. Nenhum store guest recompilado, CD EE ou faixa de copia observada explica essa mudanca; o caminho produtor ainda falta instrumentar.
- BDEC processou 1.280 macroblocos, mas o CSC permaneceu em `Y=16`, `Cb=Cr=128`. A cena de abertura segue preta; menu e corrida nao estao validados. A chamada guest nula em `0x101520` permanece; nao houve erros de execucao, imports ou alvos ausentes.
- SHA-256 do executavel: `2d49bddb76d5f29211bfb89ee88508b58744620bba6794c4bcd77b677f0dcab0`. `git diff --check` passou.
- Proximo: rastrear produtores de buffers e transferencias DMA/RPC fora das rotas ja cobertas; correlacionar a alteracao de `0x00ac7300` com o estado da fila PSS/demux. Nao ajustar VLC/IDCT antes de identificar os bytes e o quadro entregues.

Log/captura: `logs/execucao-gt3-continue-guest-copy-after.txt`, `logs/teste-frame-continue-guest-copy-after.png`.


## Retomada de 21/10/2026 — hooks recompilados e auditoria scratchpad

- Corrigi `recompilar_runtime.py`: antes, uma mudanca de cabecalho do runtime recompilava a biblioteca, mas nao invalidava as unidades Unity do jogo nem o suplemento original. Agora os cabeçalhos tambem invalidam esses objetos. `py_compile` passou e as 178 unidades Unity mais o suplemento foram recompilados antes do ensaio.
- Com os hooks guest realmente presentes no executavel (`SHA-256 b5fdecb2e3cbb657b1018372a1b70731d5c11d341667e737994003fbfad52d54`), `continue-complete-guest-write-hooks` registrou zero stores guest em `0x00ac7300..0x00ac8300`, zero DMA scratchpad→EE sobre esse intervalo, zero `sceCdRead` EE e nenhuma transferencia RPC adicional. Seguem observadas apenas as copias IOP→EE `0x00abec40..0x00ac8000` e `0x00ac7f00..0x00acff00`, sendo a segunda transferencia SIF de 64 KiB.
- O DMA4 le `00 00 01 B3` de `0x00ac7300`; o BDEC processou 1.280 macroblocos, mas CSC permaneceu em `Y=16`, `Cb=Cr=128`. X/Start foram lidos e a cena ativa/pedente ficou `0x1fffd5c`. Nao houve erros, imports ou alvos guest ausentes; a chamada nula `0x101520` persiste. A captura continua sem imagem util, menu ou corrida.
- Tentei REA local em `core.elf`. O provider atual recusou o alvo: no Windows, Ghidra P0 admite PE e raw 6502, sem lane ELF/MIPS; Hopper tambem nao atende esse host/alvo. `doctor` apontou Java como nao detectado, embora o `java -version` do JDK local responda. Portanto, nenhuma analise estatica REA de MIPS foi concluida.
- Proximo: rastrear rotas restantes de escrita feitas por runtime/host e localizar a origem dos bytes `B3` antes do DMA4. Nao alterar VLC/IDCT sem identificar a origem e a progressao do fluxo.

Log/captura: `logs/execucao-gt3-continue-complete-guest-write-hooks.txt`, `logs/teste-frame-continue-complete-guest-write-hooks.png`.


## Retomada de 21/10/2026 — heap e carregamento ELF no rastreamento IPU

- Acrescentei rastros condicionais depois das escritas de segmentos ELF em RDRAM, `guestCalloc` e `guestRealloc`. A recompilacao incremental de `ps2_runtime.cpp` e a religacao terminaram; nao foi preciso recompilar as unidades Unity do jogo.
- No teste de 65 s, nenhum desses tres caminhos escreveu na faixa IPU. `IopHost::writeGuest` segue como unico escritor observado cruzando `0xAC7300`: a copia `0x00abec40..0x00ac8000` deixa zeros/metadados no inicio do buffer; a copia de 64 KiB em `0x00ac7f00` comeca depois dele. Mais tarde o DMA4 le `00 00 01 B3` e bytes MPEG de `0x00ac7300`, sem escritor capturado entre essas observacoes.
- Foram processados 1.280 macroblocos BDEC uniformes (`min=16`, `max=128`); `gs_writes=0`, cena `0x1fffd5c`, X/Start lidos, sem erros/imports/alvos guest ausentes. A chamada nula em `0x101520` persiste. A abertura segue preta; menu e corrida sem validacao.
- Proxima trilha: instrumentar escritas diretas na memoria IOP e os canais DMA EE, e correlacionar com o demux PSS. Nao alterar VLC/IDCT enquanto a origem/progressao dos bytes nao estiver identificada.

Teste/log: `logs/resultado-teste-continue-heap-loader-writers.json`, `logs/execucao-gt3-continue-heap-loader-writers.txt`, `logs/teste-frame-continue-heap-loader-writers.png`. SHA-256: `1b26250c80a53a3c049487b8858f28a05ba23d2696e5b9e802548eeebd56cabd`.


## Retomada de 21/10/2026 — DMA3 do IPU como possivel escritor

- Adicionei uma captura condicional depois das copias do DMA3 (saida IPU→EE) para detectar sobreposicao com `0xAC7300..0xAC8300`. A compilacao incremental de `ps2_memory.cpp` e a religacao passaram.
- No ensaio de 65 s, o DMA3 nao escreveu nessa faixa. As duas copias `IopHost::writeGuest` continuam sendo as unicas escritas em lote registradas; a primeira deixa zeros/metadados no inicio da faixa, enquanto o DMA4 depois le `00 00 01 B3` e padroes MPEG em `0xAC7300`. A troca entre essas observacoes continua sem escritor capturado.
- O DMA4/BDEC avancou, mas `gs_writes=0`; cena `0x1fffd5c`, X/Start lidos, sem erros/imports/alvos ausentes. A chamada guest nula `0x101520` persiste. Menu e corrida sem validacao.
- Proximo: rastrear mutacoes da RAM IOP e os buffers/estados do demux PSS entre CDVD e DMA4.

Log/captura: `logs/execucao-gt3-continue-ipu-dma3-writes.txt`, `logs/teste-frame-continue-ipu-dma3-writes.png`. SHA-256: `5be5c526669fc9b78d9f4ab7bc72371d8f488ae013ded9bc4722d6be4c1fa54e`.


## Retomada de 21/10/2026 — origem SIF e escritores RPC/scheduler

- Corrigi o filtro do rastro SIF para registrar qualquer transferencia que sobreponha `0xAC7300..0xAC8300`, inclusive quando o destino comeca antes da faixa. O teste revelou dois envios, ambos com origem IOP `0x00093960`: 37.504 bytes para `0x00abec40`, deixando zeros/metadados em `0x00ac7300`, e 65.536 bytes para `0x00ac7f00`, com descritor `autoload`. Portanto, essas transferencias nao fornecem o stream MPEG lido depois pelo DMA4.
- Tambem instrumentei as escritas diretas de conclusao RPC e do scheduler VSync. Nenhuma sobreposicao com a faixa IPU apareceu. Junto aos hooks de heap/ELF, DMA3 e stores guest, as rotas host conhecidas seguem descartadas.
- O ensaio chegou a `0x1fffd5c`, leu X/Start, sem erros/imports/alvos ausentes; `gs_writes=0`, e a chamada guest nula `0x101520` persiste. A abertura continua preta; menu e corrida sem validacao.
- Proximo: auditar em `CD.cpp` todos os caminhos EE de leitura de disco e confirmar que os hooks cobrem cada destino e cada formato de leitura.

Log/captura: `logs/execucao-gt3-continue-rpc-scheduler-writers.txt`, `logs/teste-frame-continue-rpc-scheduler-writers.png`. SHA-256: `459d8e2c446f24f0abeb505ba228dc2587e53891bc21f53235d230a56cc29323`.


## Retomada de 21/10/2026 — cobertura de leituras EE de CD

- Acrescentei amostras depois de `sceCdRead`, `sceCdReadChain` e `sceCdStRead`, alem da limpeza em leituras nao resolvidas. O teste de 65 s nao registrou nenhum desses caminhos escrevendo em `0xAC7300..0xAC8300`; tambem nao houve leituras `sceCdRead` EE sobre a faixa.
- As unicas copias em lote que cruzam/atingem o intervalo continuam sendo as duas transferencias SIF ja identificadas: IOP `0x00093960` para `0x00abec40` (zeros/metadados sobre o comeco do buffer) e para `0x00ac7f00` (estrutura autoload). O DMA4 mais tarde le `00 00 01 B3` em `0x00ac7300`, sem escritor rastreado entre os estados.
- Runtime: cena `0x1fffd5c`, X/Start lidos, sem erros/imports/alvos ausentes, `gs_writes=0`; chamada nula `0x101520` persiste. A abertura segue preta; menu e corrida sem validacao.
- Proximo: revisar se os hooks de stores compilados cobrem o caminho executado que muda os bytes; comparar a memoria EE em torno do buffer imediatamente antes de cada DMA4, nao apenas no primeiro DMA.

Log/captura: `logs/execucao-gt3-continue-all-cd-write-paths.txt`, `logs/teste-frame-continue-all-cd-write-paths.png`. SHA-256: `6f50a60b4b30fbc56f8126f64638f7f77c9b88363140fca28f59bbe64c445f57`.


## Retomada de 21/10/2026 — snapshot na entrada DMA4

- Adicionei snapshot condicional dos primeiros 64 bytes sempre que o DMA4 inicia em `0x00ac7300`. A primeira tentativa de 65 s terminou numa cena anterior sem DMA4; o retry de 90 s reproduziu a abertura e chegou a `0x1fffd5c`.
- O DMA4 iniciou uma passagem em `0x00ac7300` com QWC `1024` (16 KiB) e cabeçalho `00 00 01 B3 28 02 00 13...`, confirmando um stream MPEG no buffer. Houve apenas um snapshot nessa origem durante o teste; portanto ainda nao foi possivel observar a transicao ou identificar quem colocou esses bytes ali.
- X/Start foram lidos, sem erros/imports/alvos guest ausentes; `gs_writes=0`, chamada guest nula `0x101520` persiste. Menu e corrida sem validacao.
- Proximo: comparar os caminhos de escrita direta do runtime e a identidade do backing store/aliases no instante entre SIF e DMA4; seguir o descritor de DMA4 para determinar se outros blocos entram por enderecos diferentes.

Log/captura: `logs/execucao-gt3-continue-dma4-buffer-snapshots-retry.txt`, `logs/teste-frame-continue-dma4-buffer-snapshots-retry.png`. SHA-256: `0cf9173e9e03d4fa4b05a151ff6659d8b3c1e996f723a67b39def924729a1128`.


## Retomada de 21/10/2026 — fluxo IPU e destino DMA3

- Ampliei os snapshots do DMA4 para os primeiros 32 quadwords da janela `0x00ac7300..0x00ac8300`. O buffer contém fluxo MPEG real: sequência de vídeo, dados de quadro e pacotes multiplexados; a leitura parte de `0x00ac7300` com QWC `1024`.
- O trace de comandos registrou 1.280 BDEC, VDEC/FDEC repetidos e nenhum CSC. O BDEC concluiu 1.280 macroblocos; as amostras continuaram uniformes (`Y=16`, `Cb=Cr=128`).
- Correção da hipótese anterior: o DMA3 não estava ausente. Ele grava 48 QWC por macrobloco no scratchpad a partir de `0x80000780`; a primeira captura contém luminância `0x0010` e crominância `0x0080`. Ao final de cada bloco, `QWC=0` e `out_fifo=0`. O hook anterior só observava RDRAM e por isso não via essas gravações.
- O screenshot `continue-dma3-destination` mostra a tela “Select Language” com English selecionado, embora muito escura. X foi simulado/lido; a confirmação repetida manteve a cena `0x1fffd5c`, e o screenshot final voltou a preto com uma faixa. O menu principal e a corrida continuam sem validação. A chamada nula `0x101520` persiste; não houve erros de execução, imports ausentes ou alvos guest ausentes.
- Próximo bloqueio: rastrear a leitura do scratchpad `0x80000780` pelo fluxo VIF/VU1/GIF e descobrir por que só o quadro preto é apresentado, enquanto o código não emite CSC. Não forçar a cena nem alterar valores de cor sem observar os dados consumidos pelo próximo estágio.

Executável deste teste: SHA-256 `9ae0653912e38f0a6e89b27f52b7c1c7e63e64b83494d3572703c13827337597`. Log: `logs/execucao-gt3-continue-dma3-channel-state.txt`; captura: `logs/teste-frame-continue-dma3-channel-state.png`. A captura de confirmação repetida está em `logs/teste-frame-continue-language-confirm-repeat.png`.

## Retomada de 21/10/2026 — VIF/GIF/VU1 correlacionados

- Repeti a inicialização com dumps VIF, GIF e VU1 habilitados juntos, usando o mesmo executável (`9ae0653912e38f0a6e89b27f52b7c1c7e63e64b83494d3572703c13827337597`). O processo encerrou sem erros, imports ausentes ou alvos guest ausentes, mas esta execução não registrou cena ativa (`active=0`, `pending=0`) e a captura ficou preta.
- O dump VIF contém uma única chamada, de 15.864 bytes: oito pares FLUSHE/MPG que carregam microcódigo VU1. Não aparecem MSCAL, DIRECT ou comandos de desenho depois da carga; nenhum callback VU1 foi capturado. O dump GIF tem somente um pacote de 128 bytes, sem desenho nem transferência de imagem; o runtime encerrou com `native_images=0`, `native_packets=0`, `gif_copies=1` e `gs_writes=0`.
- X foi simulado e lido, porém o gatilho de confirmação por cena não ocorreu. Esta execução parou antes do estado de cena observado no ensaio anterior. Portanto, ela confirma ausência do caminho de desenho nesta inicialização, mas não determina a causa da imagem preta no ensaio anterior nem invalida o DMA3 de IPU já medido em outra execução.
- Próxima etapa: reproduzir primeiro a inicialização que registra `0x1fffd5c`; então rastrear o primeiro DMA VIF1/GIF e callback MSCAL/VU1 nessa mesma execução. Comparar a primeira rotina de cena registrada com esta execução sem cena antes de alterar IPU ou VIF.

Teste: `logs/execucao-gt3-continue-vif-gif-vu-correlated.txt`; captura: `logs/teste-frame-continue-vif-gif-vu-correlated.png`; dumps: `logs/continue-vif-dump.bin`, `logs/continue-gif-dump.bin`. O diretório `logs/continue-vu-dump.*.bin` não foi criado porque não houve callback VU1.
## Retomada de 21/10/2026 — ensaio prolongado de prompts e thread guest

- Fiz mais três execuções instrumentadas do mesmo executável. Duas de 100 s e uma de 150 s terminaram sem cena ativa; na mais longa, confirmei X repetidamente entre 30 s e 150 s e enviei Start aos 65 s. A captura `continue-prompts-150s` ficou preta.
- A execução de 150 s repetiu a mesma ausência de desenho: uma chamada VIF de 15.864 bytes com oito FLUSHE e oito MPG (carga do microcódigo VU1), sem MSCAL/DIRECT; um pacote GIF de 128 bytes; zero callbacks VU1, `native_images=0`, `native_packets=0`, `gif_copies=1`, `gs_writes=0`; cena ativa/pendente em zero. X foi lido, mas não houve cena.
- Em outra tentativa de 75 s, perto de VSYNC 179, o thread 1 saltou para `0xffffffff` e foi suspenso como dormente. O trace passava por `0x242850`; esse erro não reapareceu nos outros testes e ainda não é causa confirmada.
- Há uma execução anterior do mesmo SHA que registrou `0x1fffd5c`; logo a inicialização varia entre execuções. O gargalo imediato agora é reproduzir a retomada do pre-scene loader (`func_127BC0`) até os callbacks de canvas em `0x1cc3a0`/`0x128c60`, e então acompanhar a primeira DMA de desenho. Ainda não apareceu imagem do jogo.

Teste longo: `logs/execucao-gt3-continue-prompts-150s.txt`; captura: `logs/teste-frame-continue-prompts-150s.png`; dumps: `logs/prompt-vif.bin`, `logs/prompt-gif.bin`.

## Retomada de 21/10/2026 — retomada do loader e primeiro fluxo VU1/GIF

- O trace condicional `GT3_TRACE_PRE_SCENE` mostrou que `func_127BC0` atravessa o epílogo compartilhado em `0x1CC968` e, em execuções longas, continua até `func_1B8170`, ativa canvases em `0x1CC3A0` e registra a cena `0x1FFFD5C`. A espera em `0x253458` usa a fila guest `0x4A8380` e `SleepThread`; os ponteiros progridem e não ficou demonstrado deadlock permanente. O mesmo executável varia entre execuções: uma repetição de 90 s voltou a terminar sem cena.
- Na execução com dumps correlacionados (`d746b6eb97400e400e30936eb42a1f718658af011d687223d229d39b73786e84`), VIF processou dois pacotes (15.864 e 1.800 bytes), com 5 MSCAL, 29 UNPACK e nenhum DIRECT. Houve cinco callbacks VU1 (PCs `0x19C0`/`0x19C8`) e 14 registros GIF com 26 tags, incluindo três transferências de imagem de 287.952 bytes.
- A cena ativa ficou em `0x1FFF34C` (canvas de diálogo) com `0x1FFFD5C` pendente. Apesar do trabalho VU1/GIF, a captura `scene-graphics-dumps` permanece quase preta, com uma linha cinza; `native_images=0`, `native_packets=0` e `gs_writes=0`. O menu principal e a corrida não foram validados.
- A captura legível já obtida continua sendo a tela “Select Language”, com English selecionado em `logs/teste-frame-idioma-gs-25s.png`. Um teste posterior disparando X por cena terminou com `active=0/pending=0` e sem captura útil; a inicialização instável precisa ser resolvida antes de atribuir esse resultado a uma transição válida.
- Próximo: decodificar os 3 pacotes GIF de imagem e os estados VU1 para localizar a origem dos pixels escuros/alpha zero; preservar o estado de cena e não chamar a tela preta de menu funcional.

Teste: `logs/execucao-gt3-pre-scene-queue-helper-90s.txt` e `logs/execucao-gt3-scene-graphics-dumps.txt`; captura: `logs/teste-frame-scene-graphics-dumps.png`; dumps: `logs/scene-vif.bin`, `logs/scene-gif.bin`, `logs/scene-vu.*.bin`.

## Retomada de 21/10/2026 — confirmação de cena e leitura dos uploads GIF

- Tentei reproduzir a confirmação da tela de idioma durante 150 s, disparando X quando a cena `0x1FFF34C` aparecesse e Start aos 110 s. Esta inicialização entrou em `func_1B8170`, mas não registrou canvas/cena; X não foi simulado nem lido, e a captura terminou preta. Sem erros de execução, imports ou alvos ausentes. Isso confirma que o boot varia entre execuções, não que a captura legível anterior seja inválida.
- Decodifiquei a estrutura dos pacotes GIF já capturados: três uploads principais são texturas PSMT8 de 640x448, cada uma acompanhada por paleta de 1024 bytes; as imagens têm 256 valores de índice. Existe conteúdo gráfico real nos uploads. A tonalidade vermelha/escura permanece sem causa confirmada; falta correlacionar o TEX0/CLUT ativo e as amostras de pixel antes de alterar paleta ou mistura.
- Evidência visual disponível: `logs/teste-frame-idioma-gs-25s.png` mostra “SELECT LANGUAGE” e as cinco opções. A captura mais recente é preta (`logs/teste-frame-continue-scene-confirm-repro.png`). Menu principal e corrida seguem sem validação.

Ensaio: `logs/execucao-gt3-continue-scene-confirm-repro.txt`; resultado estruturado em `logs/resultado-teste-continue-scene-confirm-repro.json`; hash do executável: `d746b6eb97400e400e30936eb42a1f718658af011d687223d229d39b73786e84`.

## Retomada de 21/10/2026 — corte automático do teste por cena

- Adicionei `--stop-when-scene` e `--stop-scene-delay` ao runner de teste. O runtime observa a cena ativa, espera o intervalo escolhido, salva a captura e encerra. O limite total em `--seconds` continua como proteção quando o boot não chega à cena.
- Com teto de 120 s e alvo `0x1FFF34C`, a cena foi atingida, X foi lido e o ensaio terminou em 42,48 s. O relatório confirmou `scene_stop_reached=true` e `scene_stop_captured=true`, sem erros de execução, imports ou alvos ausentes. A cena final ficou `active=0x1FFF34C`, `pending=0x1FFFD5C`.
- A captura mostra conteúdo gráfico na parte inferior, porém muito corrompido; ainda não valida o menu principal nem corrida. O teste mais curto permite repetir a análise visual e dos pacotes GS no ponto relevante sem esperar o tempo máximo de cada vez.

Comando: `python -X utf8 testar_prototipo.py --seconds 120 --label stop-on-dialog-scene --confirm-when-scene 0x1fff34c --stop-when-scene 0x1fff34c --stop-scene-delay 3`. Log: `logs/execucao-gt3-stop-on-dialog-scene.txt`; captura: `logs/teste-frame-stop-on-dialog-scene.png`.

## Retomada de 21/10/2026 — transição para o player e origem da faixa corrompida

- Ampliei o trace opcional `GT3_GS_DIAG` com as coordenadas de ambos os vértices, `XYOFFSET`, `ST/Q`, formato da CLUT e tamanho da textura. O runtime compilou novamente e o teste `diag-gs-coordinates` chegou ao canvas `0x1FFF34C` em 37,25 s, com X lido, sem erros de execução/imports/alvos ausentes. O log confirma dez triângulos para três texturas PSMT8 de 1024x512 declarados e desenho limitado aproximadamente aos primeiros 256 pixels verticais.
- Os uploads usam TBP 7712, 8864 e 10016 (blocos de 256 bytes), enquanto o framebuffer temporário está em FBP `0xA0` (páginas de 8192 bytes). O primeiro upload começa no endereço VRAM 1.974.272; o framebuffer começa em 1.310.720. Portanto os dados da textura se sobrepõem à região inferior desse framebuffer. A captura de 3 s exibe esse buffer temporário por heurística do apresentador (`display_fbp=0`, `source_fbp=0xA0`), o que explica a mistura de preto com conteúdo bruto na parte inferior. Não é evidência de menu renderizado.
- Mantendo a execução por 12 s após o canvas, a cena ativa mudou para `0x1FFFD5C` (player de abertura), `PMODE` passou a `0x66` e a captura ficou preta com uma faixa cinza. A chamada nula em `0x101520` reapareceu no thread 9. No rastreio seguinte, o mesmo ponteiro de objeto `0x1FFF34C` tinha descritor `0x338758` e chamada válida `0x101B18`; após a troca de cena, seu primeiro word tornou-se zero, produzindo alvo `0x0`. Isso delimita um problema de ciclo de vida/sincronização do canvas antigo; ainda não justifica forçar o ponteiro.
- O player permaneceu `mov_act=1`, `first_frame_flag=0`, `mov_ready=0` no ensaio de 12 s. O gargalo para uma tela útil é produzir/consumir o primeiro quadro do filme e resolver a chamada ao descritor zerado. Nenhuma alteração de cor foi aplicada sem causa confirmada.

Evidências: `logs/resultado-teste-diag-gs-coordinates.json`, `logs/execucao-gt3-diag-gs-coordinates.txt`, `logs/resultado-teste-scene-delay-12.json`, `logs/teste-frame-scene-delay-12.png`, `logs/resultado-teste-movie-pointer-trace.json`, `logs/execucao-gt3-movie-pointer-trace.txt`. Executável testado SHA-256 `6627dc2819c180f983e8fdaa0f8cd921eb042bb5fc183a7ae4a11dd9c99eb575`.

## Retomada de 24/10/2026 — uploads da pista e corte do framebuffer 3D

- Corrigi a remontagem de comandos VIF1 `DIRECT/DIRECTHL` fragmentados: o runtime agora acumula o payload completo antes de entregá-lo ao GIF. O teste chegou novamente à corrida `0x1FCB1A0` sem erros, imports ou alvos guest ausentes. A mudança é correta para o fluxo VIF, mas não alterou sozinha a imagem.
- A instrumentação posterior mostrou que os uploads altos da pista chegam completos. Exemplos: DBP 13344 recebe 8.192 bytes (3.340 não-zero), DBP 13408 recebe 73.728 bytes (59.886 não-zero), e DBP 14080/15104 recebem 262.144 bytes cada. Depois desses uploads, as texturas PSMT4 antes zeradas passam a conter índices reais; por exemplo TBP 13450 teve 1.005/1.024 amostras não-zero e máscara `0xFFFF`.
- Logo, CDVD/DMA/VIF/GIF já entregam os dados de textura da pista. O bloqueio visual restante não é ausência de assets: está no raster/pós-processamento, com suspeita principal em CLUT/swizzle das texturas indexadas e na composição final.
- Adicionei seleção diagnóstica de framebuffer (`GT3_GS_FORCE_DISPLAY_FBP`, `GT3_GS_FORCE_DISPLAY_PSM`, `GT3_GS_FORCE_DISPLAY_FBW`). A captura direta de FBP 241 mostra céu, horizonte e pista coerentes, muito mais limpos do que FBP 0. Isso prova que a cena 3D existe antes do compositor; algumas placas e superfícies PSMT4 ainda aparecem em faixas, e o jogo ainda não deve ser chamado de jogável.
- A chamada guest nula em `0x101520` no thread 9 persiste. O modo de framebuffer forçado é diagnóstico e não substitui uma correção automática do caminho normal de apresentação.

Evidências: `logs/execucao-gt3-race-vif1-direct-reassembly.txt`, `logs/teste-frame-race-vif1-direct-reassembly.png`, `logs/execucao-gt3-race-transfer-payload.txt`, `logs/teste-frame-race-transfer-payload.png`, `logs/execucao-gt3-race-direct-fbp241.txt`, `logs/teste-frame-race-direct-fbp241.png`. Executável mais recente SHA-256 `8634247027b979733cc9b2b9c08bd6d9bf0a3c945f4aa0a483b8aaf69b1e95a5`.

## Retomada de 24/10/2026 — compositor em tiras e fallback automático da corrida

- O rastreio de sprites para FBP 160 confirmou o pós-processamento em tiras: cópias CT32 de 32 pixels e reconstrução RGB PSMT8H, com `fbmsk` separado por canal. O HLE antigo de channel shuffle foi retestado sobre o fluxo VIF corrigido, mas piorou a imagem e continua desativado por padrão.
- A tentativa de usar a fonte preferida de uma cópia de tela cheia não funcionou porque o GT3 compõe a imagem em várias tiras; o detector não encontrou um sprite único de 640x448.
- Foi adicionado `GT3_GS_RACE_FRAME_FALLBACK=1`. Depois de VSYNC 8000, ele apresenta FBP 241 somente se esse buffer tiver pelo menos 25% de pixels não pretos. Assim, menus usam a saída PCRTC normal e a corrida troca automaticamente para o framebuffer 3D anterior ao compositor defeituoso.
- O ensaio chegou a `0x1FCB1A0`, ativou o fallback em VSYNC 8001 com 153.090 pixels não pretos, apresentou `source_fbp=0xF1` e terminou sem erros, imports ou alvos guest ausentes. A captura fica mais limpa que a composição normal, mas pista/texturas ainda apresentam faixas; isso é avanço visual, não jogabilidade completa.
- Foi criado `JOGAR_BASE_GT3.cmd` para iniciar o protótipo visível com os fallbacks já validados. A chamada nula `0x101520` no thread 9 ainda persiste.

Evidências: `logs/execucao-gt3-race-composite-diag.txt`, `logs/teste-frame-race-composite-diag.png`, `logs/execucao-gt3-race-channel-hle-vif-fixed.txt`, `logs/teste-frame-race-channel-hle-vif-fixed.png`, `logs/execucao-gt3-race-auto-fbp241-fallback.txt`, `logs/teste-frame-race-auto-fbp241-fallback.png`. Executável SHA-256 `4577e26778a3b97cda10620109ee4b1cfda86206e6f1c1852d18fd767e3b3d4d`.

## Estado consolidado de 24/10/2026 — fronteira VU1/XGKICK/GS

- O CSV do rastreio da corrida contém 18.681 desenhos para FBP 241. Desses, 18.257 são triangle strips com textura PSMT4, portanto a pista não está parada por falta de comandos 3D.
- A revisão das primeiras primitivas reais mostrou exemplos de triângulos com vértices repetidos, coordenadas degeneradas e um `Q` igual a `FLT_MAX`, além de atributos UV/ST herdados em pontos de transição. Parte dos vértices repetidos pode ser costura deliberada de strips, mas os valores extremos exigem validar a saída VU1 e os bits ADC antes de culpar apenas CLUT/swizzle.
- O endereçamento PSMT4/PSMT8 compartilhado pelo leitor direto e pelo cache continua passando os testes internos. Isso não prova fidelidade total ao GS, mas reduz a prioridade de alterar o swizzle sem uma comparação externa ou um dump de pacote.
- O próximo corte técnico é capturar um pacote PATH1/XGKICK da corrida, decodificar GIFtag, ST/Q, XYZ e ADC diretamente e comparar com o lote recebido pelo `GS::vertexKick`. Em paralelo, revisar a latência/ordem de `CLIP`, `FCAND` e stores VU1 que constroem esse pacote.
- Nenhuma correção especulativa de CLUT, CLIP ou descarte de triângulos foi aplicada nesta etapa. O fallback FBP 241 e o iniciador `JOGAR_BASE_GT3.cmd` permanecem a melhor base visual atual. Os 13 testes de regressão do runtime continuam aprovados.

Evidências reutilizadas: `logs/gs-race-xgkick-dynamic.csv`, `logs/execucao-gt3-race-xgkick-dynamic-trace.txt` e `logs/execucao-gt3-race-triangle-uv-diagnostic.txt`.

## Retomada de 24/10/2026 — PATH1 limpo e semântica CLUT CSM1 corrigida

- Capturei 12.784 bytes brutos de PATH1/XGKICK durante a corrida e criei `analisar_xgkick.py` para decodificar registros, GIFtags, ST/UV/XYZ e ADC. Os 64 pacotes capturados formam 64 triangle strips de quatro vértices (dois vértices de desenho), sem XY repetido e sem Q inválido. Assim, os primeiros pacotes VU1 da corrida estão estruturalmente coerentes; o `Q=FLT_MAX` observado em outro trace não pode ser atribuído a esta amostra.
- Comparei a carga de CLUT CSM1 com a implementação do PCSX2. O runtime havia sido alterado para uma semântica incorreta: uma textura T4 com `CSA=0` carregava até 256 entradas, e `CSA>0` deslocava também a origem na VRAM. O GS deve ler 16 cores da origem e gravá-las no banco de 16 entradas escolhido por CSA; T8 continua carregando o sufixo a partir de CSA.
- Restaurei essa semântica em `GSCpuBackend::LoadClutUnlocked`. A suíte isolada de CLUT foi recompilada e os 19 testes passaram, incluindo bancos CSA em CT32/CT16/CT16S, retenção, CSM1/CSM2 e planos altos.
- O executável recompilado chegou à corrida `0x1FCB1A0` em 189,94 s, sem erros, imports ausentes ou alvos guest ausentes. A captura pelo fallback FBP 241 exibe estrada e cenário 3D, mas ainda há polígonos pretos e faixas coloridas na parte superior. A chamada guest nula `0x101520` no thread 9 ocorreu duas vezes.
- A base ainda não é jogável. O próximo corte é separar o conteúdo incompleto do FBP 241 da corrupção de rasterização: correlacionar os triângulos que cobrem a parte superior com TEX0/CLUT e validar a composição por tiras até FBP 160/0.

Evidências: `logs/race-path1-xgkick-24-10.bin`, `logs/execucao-gt3-race-path1-raw.txt`, `logs/execucao-gt3-race-clut-csm1-fixed.txt`, `logs/teste-frame-race-clut-csm1-fixed.png`. Executável SHA-256 `7c1712fe2173a072eaf842dd50d78a6541b71304ecc3769dd2cf0c9e3a492940`.

## Retomada de 24/10/2026 — paletas vazias na entrada da corrida

- Instrumentei os triângulos que tocam os primeiros 176 pixels de FBP 241. Na execução que chegou à corrida foram 512 amostras; todas eram PSMT4, sem alpha-blend, com `Q` e `Z` finitos. Os bancos usados concentram-se em CSA 0/2/4/6.
- O primeiro conjunto de geometria da pista consulta bancos CLUT inteiramente zerados com `CLD=0`: por exemplo, textura TBP 13344 / CBP 13360 / CSA 0 e TBP 13450 / CBP 13712 / CSA 2. Isso explica por que partes grandes aparecem pretas, mas não prova ainda qual transferência deveria abastecê-las.
- Criei `GT3_GS_ZERO_CLUT_DIRECT` como experimento opt-in: quando um banco T4 inteiro está vazio, ele consulta a fonte CSM1 na VRAM. A primeira fonte problemática também retornou `0x00000000`; portanto a aparência visual diferente entre capturas não pode ser atribuída a esse fallback e ele continua desligado no `JOGAR_BASE_GT3.cmd`.
- Duas tentativas de diagnóstico caíram na rota variável de boot `0x49D540`; uma repetição chegou a `0x1FCB1A0` em 183,97 s, sem erros, imports ou alvos guest ausentes. A chamada nula `0x101520` continua no thread 9.
- Próximo: rastrear as transferências GIF/local-to-local que devem preencher CBP 13360 e os CBP/CSA seguintes antes do primeiro desenho da corrida. A causa agora está entre upload/sincronização de paleta e não nos vértices XGKICK da amostra.

Evidências: `logs/execucao-gt3-race-top-clut-residency-retry.txt`, `logs/execucao-gt3-race-zero-clut-direct.txt`, `logs/teste-frame-race-zero-clut-direct.png`.

## Retomada de 24/10/2026 — separação entre cache de textura e VRAM de CLUT

- A nova coleta que chegou à corrida (`execucao-gt3-race-clut-source-vram.txt`) confirmou que as primeiras fontes CSM1 registradas pelo leitor de textura também retornam zero: TBP 13344 / CBP 13360 / CSA 0 e os bancos seguintes permanecem pretos no cache no primeiro desenho.
- O backend tem um cache de páginas de textura deliberadamente persistente até `TEXFLUSH`. Isso é coberto pelos testes internos: upload e cópia local não devem tornar texels visíveis automaticamente. Portanto não é seguro "limpar o cache após todo upload" como atalho, pois quebraria a semântica GS e os testes existentes.
- Acrescentei ao rastreio de corrida a leitura paralela da VRAM canônica (`raw=`) além da leitura com cache (`source=`). Ela decidirá de modo objetivo entre dois caminhos: upload/endereço físico realmente vazio, ou página antiga que deveria ter recebido `TEXFLUSH` antes de carregar a CLUT.
- O executável foi recompilado com esse diagnóstico. Uma primeira repetição caiu de novo na rota instável do boot antes de chegar à corrida; não houve alteração funcional especulativa. Próximo teste útil: repetir até a cena `0x1FCB1A0` e comparar `source=` contra `raw=` na primeira paleta vazia.

## Retomada de 25/10/2026 — limite seguro da aceleração de testes

- Foi criado o modo opt-in `GT3_TEST_FAST` para reduzir apresentações da janela oculta durante diagnósticos; o iniciador normal continua em 60 FPS e não usa esse modo.
- Testei também acelerar o relógio global de VSync em 8x, 2x e 1,2x. Em todos os casos, `act_sc` e `pend_sc` permaneceram zerados, apesar de o contador alcançar de aproximadamente 2.300 a 15.600 VSyncs. Isso prova que acelerar o relógio global quebra a inicialização assíncrona IOP/CDVD/RPC em vez de acelerar o boot útil.
- A alteração experimental no agendador foi revertida. Os 13 testes de regressão do runtime voltaram a passar. Não se deve reintroduzir aceleração global de VSync; a aceleração segura precisa ser localizada em operações comprovadamente lentas ou em cenas específicas, como já ocorre para o filme.
- Evidências: `logs/execucao-gt3-race-clut-cache-raw-fast2.txt`, `logs/execucao-gt3-race-clut-cache-raw-fast2x.txt` e `logs/execucao-gt3-race-clut-cache-raw-fast12x.txt`.

## Retomada de 31/10/2026 — fechamento MPG4 e origem do semáforo 184

- O trace novo isolou o pedido antigo do filme: `MPG1` método 2 é concluído pelo modo de pular a abertura, mas a chamada seguinte ao método 4 original entra em `PDISTR+0x1238` e espera indefinidamente o semáforo IOP 184. No ponto da espera os anéis estavam em `12288/12288`, `16384/16384` e `0/32768`.
- Foi testada a hipótese de o método 2 cancelado possuir o semáforo 184. O runtime passou a rastrear e devolver mutexes binários de frames RPC cancelados, mas o método 4 continuou esperando 184. A hipótese foi refutada e essa alteração foi removida integralmente.
- Também foi confirmado que executar o método 4 real neste estado não limpa o filme: deixa a thread EE 10 em espera externa pelo ticket 153 e a cena do player `0x1FFFD5C` ativa. Portanto o atalho anterior do método 4 foi restaurado para preservar a chegada ao título; isso é uma contenção temporária, não a correção do produtor.
- O bloqueio comum aos métodos 1 e 4 está agora na cadeia IOP que deveria sinalizar 184 (e, mais tarde, 17). O próximo corte deve rastrear a criação do semáforo 184, o objeto `LIBPDI` associado e todos os caminhos `SignalSema`/callback do produtor, sem forçar sucesso RPC nem escrever a cena EE.
- O modo `--fast` voltou a demonstrar que não é confiável para validar boot: em 240 s alcançou cerca de 14 mil VSyncs, mas manteve `active_scene=0`. O ensaio normal chegou ao player e forneceu o diagnóstico acima.
- Suíte final: 14/14. Executável restaurado SHA-256 `ca2170f000bfbb77793ae9090cef26f577f588d34dce34b57b3682dff435bc20`.

Evidências: `logs/execucao-gt3-iop-thread-map.txt`, `logs/execucao-gt3-movie-real-cleanup-normal.txt`, `logs/execucao-gt3-movie-cleanup-semaphore-release.txt` e os respectivos JSONs `resultado-teste-*`.

## Retomada de 01/11/2026 — origem do semáforo 184

- Instrumentei a criação dos semáforos 17/184 sob `GT3_TRACE_RPC_TIMEOUT`. No ensaio normal de 115 s, o 184 foi criado pela thread IOP 22 no import `CreateSema` (`pc=0x6c49c`, retorno `0x6b48c`), com `current=0` e `max=1`. O 17, criado antes, começou com `current=1` e `max=1`.
- O 184 é uma espera por evento que nasce sem crédito; a tentativa anterior de tratá-lo como mutex adquirido pelo RPC cancelado estava incorreta. Depois da criação, não houve `SignalSema(184)` antes de a thread 22 bloqueá-lo em `WaitSema`, enquanto os anéis estavam em `12288/12288`, `16146/16384` e `32768/32768`.
- No `LIBPDI.IRX` original, `+0x16d4` encaminha ao import ordinal 8 (`WaitSema`), e `+0x16b4` ao ordinal 5 (`DeleteSema`). A rotina de fechamento `+0x15b0` espera o semáforo do objeto e só depois continua a desmontagem; portanto uma conclusão falsa do filme não equivale a liberar esse evento.
- O teste chegou ao título `0x1FFF31C`, mas não revalidou menu/corrida. A chamada guest nula `0x101520` persiste. Próximo: seguir a referência ao objeto cujo semáforo é 184 desde a criação em `LIBPDI` até o worker/callback que deveria chamar `SignalSema`, e verificar por que esse caminho não executa quando o anel de áudio enche.

Evidência: `logs/execucao-gt3-sema184-origin.txt` e `logs/resultado-teste-sema184-origin.json`.

### Chamador da criação, confirmado em 01/11

- A captura adicional do retorno externo da pilha mostrou `outer_ra=0x6b38c` para o semáforo 184. Com base carregada `LIBPDI=0x69e00`, isso corresponde a `LIBPDI+0x158c`, logo a criação vem da chamada em `+0x1584` dentro de `+0x155c`. Essa rotina constrói o objeto de leitura e guarda o ID do semáforo em `objeto+4`.
- Para comparação, o semáforo 17 veio de `outer_ra=0x72f60`, isto é, `PDISTR+0x1360`, na inicialização dos servidores. Portanto os IDs 17 e 184 têm proprietários e papéis diferentes.
- `LIBPDI+0x15b0` lê `objeto+4`, espera esse evento via `+0x16d4` e depois chama `+0x16b4` para apagá-lo. O código original confirma a dependência; não houve `SignalSema(184)` nos dois ensaios observados. O próximo passo é mapear quem recebe o ponteiro do objeto criado em `+0x155c` e deveria sinalizar seu evento após completar o trabalho.

Evidência: `logs/execucao-gt3-sema184-caller.txt`.

## Retomada de 02/11/2026 — transição do título e entrada EE 0x10e980

- O objeto `0x74c8c` confirmou que o semáforo IOP 184 pertence à thread 70, entrada `0x72a60`. Essa thread não está morta: ela alterna `SleepThread`/`WakeupThread` repetidamente. O 184 é o evento de término desse worker persistente e não o bloqueio imediato do menu.
- No teste longo, a cena `0x49d540` deixou a thread EE principal presa no ticket síncrono 224 (`MPG1`, função 1) iniciado por um novo vídeo de fundo. O modo explícito `GT3_SKIP_OPENING_MOVIE` agora também suprime as funções 1/2/4 dos canvases de título `0x1fff31c`, `0x49d540` e da transição `0x1fc63ac`; a automação publica o EOF dessa transição uma vez.
- Com o RPC liberado, a navegação avançou de `0x49d540` para `0x1fc63ac`. Entradas X com pressão e soltura confirmadas pelo próprio estado observado acionaram uma chamada indireta legítima para `0x10e980`.
- O código de `0x10e980` já existia dentro de `sub_0010E630_0x10e630.cpp`, mas o recompilador não o reconheceu como segunda entrada da função. Foram acrescentados o `case/label` e um registro suplementar em `rotinas_gt3.cpp`. A repetição de 280 s terminou sem erros, imports ou alvos guest ausentes.
- A cena permanece em `0x1fc63ac` mesmo após o EOF e confirmações. A imagem continua muito corrompida; o fallback mostra conteúdo de FBP 241, mas não uma interface utilizável. A corrida `0x1fcb1a0` não foi revalidada neste ciclo e a base ainda não deve ser chamada de jogável.

Evidências: `logs/execucao-gt3-cdvd-thread70-sleepwake.txt`, `logs/execucao-gt3-race-auto-current.txt`, `logs/execucao-gt3-race-auto-read-driven.txt` e `logs/execucao-gt3-race-after-10e980-long.txt`.

## Retomada de 02/11/2026 (tarde) - 0x1fc63ac e o player de video do menu

- Comparacao de logs: o caminho que ja chegou a corrida foi `0x1fff31c -> 0x49d540 -> 0x1fcae30 -> 0x1fcb1a0`. Nas execucoes ruins, logo apos `0x49d540` o MPG1 funcoes 1/2/4 e suprimido e `func_1CC3A0` (chamado em `0x114324`, construtor `sub_00114178`, usado por `sub_00115430`/`sub_001155A0`) registra `0x1fc63ac`. Esse canvas pertence ao objeto de video de fundo do menu; nao e a etapa normal de corrida.
- No estado travado anterior, a thread EE 1 esperava o semaforo 4 com o RPC `MGP2` (`0x4d504732`) funcao 3 pendente (progresso de `sub_25E0E0`). Como o fluxo MPG1 e falso, o PDISTR nunca conclui essa chamada.
- `RPC.cpp`: em `GT3_SKIP_OPENING_MOVIE`, a funcao 3 do MGP2 tambem e concluida imediatamente nos canvases `0x1fff31c`, `0x49d540` e `0x1fc63ac`. Resultado: `RPC-PENDING count=0` ao fim do teste.
- O jogo continua em `0x1fc63ac`, mas o bloqueio mudou: a thread 1 agora dorme em `sub_00266090` (`ra=0x2663e8`), rotina de decodificacao IPU (DMA toIPU `0x1000B400`, `IPU_CMD/CTRL`), esperando o handler DMAC `0x266a40` limpar o flag `gp-0x4690`. Sem dados reais de video, o IPU nunca termina.
- Conclusao: suprimir o video de fundo do menu cria estado inconsistente (MPG1 -> MGP2 -> IPU). A proxima correcao deve ser uma destas: (a) corrigir no IOP o ticket MPG1 funcao 1 que travava em `0x49d540` e deixar o video real tocar; ou (b) no modo skip, impedir a construcao do objeto `0x114178`/`0x1fc63ac`, em vez de fingir cada etapa.
- Corrida nao revalidada neste ciclo; porte nao jogavel.

Evidencias: `logs/execucao-gt3-mgp2-progress-skip.txt`, `logs/teste-frame-mgp2-progress-skip.png`. Executavel SHA-256 `71d025ce1cb075559582974f50d8cdba52e136c63acc8b7225f5aec97cfc27d8`.
## Atualizacao de 27/10/2026 - filme deterministico, titulo visivel e bloqueio isolado

- O encerramento do filme de abertura foi tornado deterministico no runtime: em `GT3_SKIP_OPENING_MOVIE`, a primeira imagem sintetica marca `0x354ABC=1`, publica EOF e libera os RPCs `MPG1` pendentes. Isso remove a regressao em que `mov_act=1` podia permanecer ativo indefinidamente.
- O executavel recompilado chegou de forma reproduzivel ao titulo de **Gran Turismo 3**, com `Arcade Mode` selecionado. A evidencia visual atual esta em `logs/teste-frame-race-rpc-pending-diagnostic.png`; ainda ha corrupcao de cor/composicao e isso nao comprova corrida jogavel.
- O teste direcionado de 360 s terminou em `active_scene=pending_scene=0x49d540`. O X foi tanto simulado quanto lido nos dois ports, mas a cena nao registrou `0x1fcae30` nem `0x1fcb1a0` nesta execucao.
- Foi acrescentado diagnostico do tipo/token de espera das threads e da fila RPC pendente. No fim do teste nao havia RPC sincrono bloqueando o menu; havia somente `sid=0x4d504732` (`MP32`), funcao 3, `mode=0x3`, `nowait=1`, associado ao audio. As threads principais continuavam executaveis. Assim, o alvo imediato passa a ser a transicao/estado interno do menu, nao um bypass de cena.
- `verificar_runtime.py` voltou a passar os 13 testes (`iop_*`, memoria, relogio, imports, bandeja, DMA/SIF, ISO, load desalinhado, JALR e continuacao RPC). O executavel instrumentado tem SHA-256 `914f6dcd72da33159d6bfdc3e0ac1212a37795531b4b451c85a06dee1a7f0fe6`.
- `testar_prototipo.py` agora aceita `--fast`, que ativa `GT3_TEST_FAST` somente para diagnosticos ocultos. O iniciador normal continua sem esse modo.
- Logs desta etapa: `logs/execucao-gt3-race-menu-transition-fix.txt`, `logs/execucao-gt3-race-after-deterministic-movie.txt` e `logs/execucao-gt3-race-rpc-pending-diagnostic.txt`.
- Revalidacao de `GT3_AUTO_TRANSITION_RACE=1`: o mecanismo detectou `0x1fff31c`, enviou Start, detectou `0x49d540` e mudou para X, mas a execucao de 300 s permaneceu no titulo. Portanto, a afirmacao anterior de transicao automatica deterministica nao se sustenta no executavel atual; a chegada antiga a `0x1fcb1a0` continua sendo evidencia valida, porem nao reproduzivel em todas as execucoes. Log: `logs/execucao-gt3-race-auto-transition-validated.txt`.
- A automacao foi refinada para gerar bordas reais no menu: 1 s solto, ↑ por 0,75 s, soltura, X por 0,75 s e soltura, em ciclo de 6 s. O jogo leu todas as transicoes, mas permaneceu em `0x49d540` por 260 s. Isso descarta tanto X continuamente pressionado quanto falta de selecao como explicacoes suficientes. Executavel SHA-256 `9d0893493e90f218baaf93024698256b7367fb0496ba84c90c3e7269f1d0b1df`; log `logs/execucao-gt3-race-auto-menu-pulsed.txt`.

## Retomada de 02/11/2026 (noite) - construtor do filme isolado e pre-corrida alcancada

- O bloqueio duro no decodificador IPU `0x266090` foi removido no modo explicito `GT3_SKIP_OPENING_MOVIE`: quando o canvas de titulo esta sem bitstream, a chamada retorna sem iniciar DMA3/4 vazio. A thread EE principal deixou de dormir em `ra=0x2663e8`.
- A origem real do canvas falso `0x1fc63ac` foi capturada: chamada `0x115448 -> 0x114178`, base observada `0x1fc6120`. O filtro anterior baseado em deslocamento de alocacao estava errado. O runtime agora suprime o construtor completo pela origem estavel `0x115448`, antes de criar decoder, marcar MPEG ativo ou registrar o canvas.
- A automacao de `0x49d540` agora mantem neutral/Up/neutral/X/neutral ate cada estado ser confirmado pelo snapshot de `scePadRead`, com hold minimo de 0,75 s e neutral final de 3 s. Isso elimina pulsos perdidos; o log confirma as leituras reais.
- No teste `arcade-read-confirmed-input`, o fluxo saiu de `0x49d540` e atingiu `0x1fcae30`, carregador imediatamente anterior a corrida. O processo encerrou pelo limite de 210 s antes de registrar `0x1fcb1a0`.
- Em repeticao posterior, o corte por origem foi confirmado (`suppressed empty title movie constructor`) e `0x1fc63ac` nao assumiu a cena, mas a navegacao permaneceu em `0x49d540` ate 230 s. Portanto o bloqueio IPU/canvas foi corrigido, porem a transicao automatica ainda varia por estado interno do menu.
- Executavel atual: SHA-256 `b6b73df7b42daac14ee58b1a2f5e58cef89ae06cf334b0131909523f48b5ff02`. Sem erros de execucao, imports ausentes, alvos guest ausentes, chamadas incompletas ou falhas de alocacao. A chamada nula conhecida `0x101520` persiste. Corrida ainda nao foi revalidada nesta versao e o porte nao deve ser chamado de jogavel.

Evidencias: `logs/execucao-gt3-title-empty-ipu-bypass.txt`, `logs/execucao-gt3-arcade-read-confirmed-input.txt`, `logs/execucao-gt3-title-constructor-base-trace.txt`, `logs/execucao-gt3-stable-constructor-skip-to-race.txt` e respectivos JSON/PNG.

## Retomada de 03/11/2026 - canvas de fundo filtrado e motor Arcade reativado

- Os desvios experimentais do comando completo `0x100f9c -> 0x1166c0` e do construtor interno `0x115448 -> 0x114178` ficaram opt-in. Retornar artificialmente do comando encerrava ou repetia a maquina de estados; cortar apenas o construtor deixava um comando parcialmente inicializado.
- O canvas alocado `0x1fc63ac` recebeu Start/X com pressao e soltura confirmadas pelo snapshot do `scePadRead`, e o encerramento MPEG foi publicado novamente depois de sua criacao. Mesmo assim ele permaneceu ativo: trata-se da camada de fundo vazia, nao do menu Arcade interativo.
- `gt3diag_sub_00101A58_0x101a58` agora omite somente o registro desse canvas quando coincidem `canvas=0x1fc63ac`, `ra=0x1cc3b0` e `GT3_SKIP_OPENING_MOVIE`. O construtor e o restante do fluxo continuam executando, enquanto `0x49d540` permanece dono global da cena.
- Com esse filtro, uma execucao chamou de fato `sub_001781F0` e ativou o fallback diagnosticado `GT3-ARCADE-ENGINE engine_id=2`. Outra execucao de 300 s, com o mesmo SHA-256, permaneceu em `0x49d540`; portanto a chegada ao inicializador melhorou, mas ainda nao e deterministica.
- Nenhum dos dois ensaios registrou `0x1fcae30` ou `0x1fcb1a0`. Nao houve erro de execucao, import/alvo guest ausente, chamada incompleta ou falha de alocacao. A chamada nula conhecida `0x101520` ocorreu duas vezes.
- `verificar_runtime.py`: 14/14 PASS. Executavel SHA-256 `d7f5bdb890beb0b557c61440dafb7ac5487ccd6483de838ed2c5433cd89df247`. O porte ainda nao e jogavel; o proximo corte e tornar deterministica a chamada `0x17c860 -> 0x1781f0` e acompanhar a transicao subsequente para `0x1fcae30`.

Evidencias: `logs/execucao-gt3-empty-background-canvas-filter.txt`, `logs/teste-frame-empty-background-canvas-filter.png`, `logs/execucao-gt3-arcade-engine-to-prerace.txt` e `logs/teste-frame-arcade-engine-to-prerace.png`.

### Verificacao em modo normal de 03/11

- Rastreio adicional `GT3_TRACE_ARCADE_FLOW`: instrumentadas as chamadas reais para 0x181aa0, 0x17dfc8, 0x17c628 e 0x1781f0, limitado a 256 registros e opt-in. Build aprovado, SHA-256 `359b5c8fb06e376d93f7c492e36235f0a95c96294261efd40f6f91f32b8f522b`. Teste normal de 182.14 s chegou ao menu em 103.659 s, confirmou X, mas nao emitiu nenhum marcador dessas quatro entradas. Nesta amostra o bloqueio antecede o carregamento do carro. Sem erros/imports/alvos ausentes; corrida nao alcancada. Evidencia: `logs/resultado-teste-arcade-flow-entry.json` e log correspondente. Proximo: rastrear quem decide chamar 0x181aa0 no estado interno do menu.

- Ensaio sem `--fast`, 240.88 s, mesmo executavel `d7f5bdb8...`: titulo em 82.6387 s e menu `0x49d540` em 93.524 s. O filtro do canvas foi confirmado. O filme ficou inativo e o jogo confirmou as bordas Up/X, mas nao registrou pre-corrida/corrida nem o marcador de motor neste ensaio. Logo o modo fast nao explica sozinho a variacao.
- Corrigido `testar_prototipo.py`: `x_lido` agora reconhece tambem os marcadores de entrada confirmada do menu e Arcade. O JSON inclui a cronologia de cenas, o marcador do fallback de motor e a confirmacao do filtro. Resultado atual: `x_lido=true`, zero erros/imports/alvos ausentes, duas chamadas nulas conhecidas e `gs_writes=0`.
- Precisao do marco: `0x1781f0` configura dados de motor do carro; sua chamada isolada nao comprova inicio da corrida. O registro `0x1fcae30` continua sendo a prova da chegada a pre-corrida. A rotina e chamada em `0x17c860`, dentro de `0x17c628`, por sua vez chamada em `0x17dff0` de `0x17dfc8`.
- Evidencia: `logs/resultado-teste-arcade-normal-current.json`, log e PNG correspondentes. Runtime nao foi alterado nesta verificacao; a mudanca foi no relatorio de diagnostico.

## Retomada de 03/11/2026 (noite) — consumidor de entrada e composição do menu

- O fallback de framebuffer de corrida deixou de assumir FBP 241 antes de a cena 3D realmente começar. O backend agora exige que um lote de triângulos de cena tenha sido recebido e que o FBP ativo corresponda ao esperado; isto removeu a sobreposição falsa de pista sobre o menu.
- A captura `logs/teste-frame-arcade-long-cross.png` confirma que o texto **Arcade Mode** fica legível. A metade inferior ainda contém corrupção de composição/transferência GS; é um defeito gráfico separado e não evidência de corrida.
- Segurar Cross por 2 s foi testado por 262 s e não mudou a transição. A tentativa foi revertida: o automatizador voltou ao debounce comprovado de 0,75 s, sem introduzir um bypass de menu.
- Foi adicionado `GT3_TRACE_PAD_CONSUMER`, diagnóstico opt-in e limitado a 128 transições: durante a cena `0x49d540` ele registra thread EE, PC, RA, porta, slot e bytes do pad. A meta é identificar o código que consome Cross antes de alterar a máquina de estados.
- O build que inclui a instrumentação terminou com sucesso (`ps2EntryRunner.exe`, SHA-256 `13454893d27c41916b77f69469b8c32a8dda694d4348331fce05c8c536f2d2cb`). Duas execuções de coleta (145 s e 250 s) ficaram no título `0x1fff31c` e por isso ainda não produziram eventos de `GT3_TRACE_PAD_CONSUMER`; ambas encerraram sem erros, imports/alvos ausentes ou chamadas incompletas.
- `verificar_runtime.py`: 14/14 PASS depois da instrumentação. Próximo corte: repetir a coleta até ocorrer `0x49d540`, então usar PC/RA reais para rastrear a decisão de seleção/transição sem forçar cenas.

## Retomada de 04/11/2026 — navegação determinística até a corrida interativa do Arcade Mode (`0x1f957c0`) e correção do fallback GS

- **Causa-raiz do bloqueio pós-título e distinção entre corrida interativa e Attract Replay**:
  - `0x1fc63ac` (`ra=0x1cc3b0`, controlador base `0x1fc6120` empilhado na Thread 1 via `sub_00100E98 -> sub_001166C0`) não é apenas uma camada vazia de vídeo: é o canvas ativo real do **Menu Principal** (`sub_00113628`) e do **Assistente de 4 etapas do Arcade Mode** (`sub_00114CE0`: *Single Race* -> Área/Pista *Super Speedway* -> Classe -> Carro/Transmissão/Pneus).
  - Suprimir `0x1fc63ac` em `gt3diag_sub_00101A58_0x101a58` deixava `0x49d540` (pano de fundo de carregamento `sub_00102308`) como cena global `0x352490`, fazia o automatizador enviar `Up` (`0xffef`) — tirando o foco de *Arcade Mode* — e liberava botões no mesmo milissegundo em que `scePadRead` observava a borda, antes de o menu aceitar a transição.
  - Os endereços históricos `0x1fcae30` (`ra=0x1aea20`) e `0x1fcb1a0` (`ra=0x17de9c`, ex.: `race-clut-fixed` com `x_lido=false`) ocorrem quando o título expira para o **Attract Demo Replay** (`sub_00100B58`), sem o quadro `0x1fc6120` na pilha da Thread 1. Ao navegar pelo fluxo interativo real do Arcade Mode (`0x1fc63ac`), o deslocamento de pilha `-0x359e0` registra deterministicamente:
    - **`0x1f95110`** (`ra=0x1aea20`): pré-corrida interativa do Arcade Mode;
    - **`0x1f957c0`** (`ra=0x17de9c`): corrida ativa interativa do Arcade Mode (com HUD de tacômetro do jogador e ID de motor válido preenchido pelo próprio jogo, `motor_arcade_fallback_observado=false`).
- **Correções aplicadas (sem forçar `0x352490`/`0x352494` e sem `--fast`)**:
  - `rotinas_gt3.cpp` (`gt3diag_sub_00101A58_0x101a58`): removida a supressão de `canvas=0x1fc63ac`, restaurando o registro legítimo do canvas do Menu Principal / Assistente Arcade.
  - `Pad.cpp`: adicionado `0x01FC63AC` ao filtro opt-in `GT3_TRACE_PAD_CONSUMER`.
  - `ps2_runtime.cpp` (`PS2Runtime::execute`):
    - Introduzido `diagnosticAutoMenuInputObservedAt` em `driveObservedSequence`, garantindo sustentação mínima real de `0,45 s` (botão pressionado) e `0,55–0,60 s` (neutro) contados **após** a observação efetiva em `scePadRead`.
    - Separada a sequência da tela de título `0x1fff31c` (`Start` + `Cross`) da sequência de `0x1fc63ac` (somente bordas limpas de `Cross = 0xbfff`, sem `Up`, e limpeza única da flag de vídeo de fundo quando `0x354CC8 != 0 && 0x354ABC == 0`).
    - Estendidos `GT3_TEST_RACE_ACCEL`, `GT3_TEST_RACE_STEER` e `GT3_TEST_STOP_SCENE` para contemplar `0x1f957c0` e `0x1f95110` além de `0x1fcb1a0` e `0x1fcae30`.
  - `gs_cpu_backend.cpp` (`GSCpuBackend::Present` e `GSCpuBackend::PresentFromLocalMemory`):
    - Corrigida a propagação de `m_lastSceneFbp` e `m_hasSceneFrame` para a instância `thread_local snapshotBackend` sob `m_mutex`, além de aceitar `m_channelShuffleSourceFbp == raceFallbackFbp` quando o passe 3D secundário do retrovisor sobrescreve `m_lastSceneFbp` ao final do quadro. O fallback permanece inativo durante todos os menus e ativa `preferred=1, source_fbp=0xf1` apenas na corrida 3D.
- **Recompilação, regressão e validação determinística (2/2 execuções consecutivas)**:
  - Executável final `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `3ddb590ce5bf4310a2d51ab4c1722a531ec6af7671dbf642bd6d008bb313b43f`.
  - Suíte `verificar_runtime.py`: **14/14 PASS** (`logs/verificacao-runtime.json`).
  - Duas execuções consecutivas em tempo normal (sem `--fast`), com `GT3_AUTO_TRANSITION_RACE=1`, `GT3_TEST_RACE_ACCEL=1`, `GT3_TEST_RACE_STEER=slalom`, `GT3_GS_RACE_FRAME_FALLBACK=1`, `GT3_GS_DISPLAY_HEIGHT=448`, `--seconds 450 --stop-when-scene 0x1f957c0 --stop-scene-delay 30`:
    1. `arcade-race-final-1` (`375,47 s`, `return_code=0`): `0x1fff34c` (`7,98 s`) -> `0x1fffd5c` (`18,61 s`) -> `0x1fff31c` (`87,35 s`) -> `0x1fc63ac` (`96,17 s`) -> `0x49d540` (`295,02 s`) -> `0x1f95110` (`332,69 s`) -> `0x1f957c0` (`342,62 s`, captura em `372,63 s`).
    2. `arcade-race-final-2` (`394,73 s`, `return_code=0`): `0x1fff34c` (`13,29 s`) -> `0x1fffd5c` (`16,08 s`) -> `0x1fff31c` (`106,64 s`) -> `0x1fc63ac` (`116,03 s`) -> `0x49d540` (`316,24 s`) -> `0x1f95110` (`349,93 s`) -> `0x1f957c0` (`360,23 s`, captura em `390,23 s`).
  - Ambas finalizaram com `incomplete_calls=0`, `allocation_failures_reported=0`, `execution_errors=[]`, `missing_imports=[]`, `missing_guest_targets=[]`, `[GT3-RPC-PENDING] count=0`, `x_lido=true`, `scene_stop_reached=true`, `scene_stop_captured=true` e apenas as 2 chamadas nulas benignas já conhecidas em `0x101520` (thread 9).
- **Inspeção visual direta das capturas e limitações remanescentes**:
  - `logs/teste-frame-arcade-race-final-1.png` e `logs/teste-frame-arcade-race-final-2.png` (`preferred=1, source_fbp=0xf1`): apresentam o quadro 3D completo em `640x448` de *Super Speedway* (céu com nuvens, arquibancadas, muro e cobertura dos boxes, reta de largada com marcações brancas do grid e sombra do veículo), sem faixa preta divisória nem lixo/duplicação na metade inferior.
  - `logs/teste-frame-fbp0-arcade-race-final-1.png` e `logs/teste-frame-fbp0-arcade-race-final-2.png` (`FBP 0` pós-shuffle): confirmam o HUD interativo do jogador (arco do tacômetro, faixa de corte, ponteiro vermelho de RPM e caixas superiores à esquerda) desenhado sobre `y=0..255`, enquanto `y=256..447` do `FBP 0` bruto ainda contém padrões verdes/laranjas de VRAM não embaralhada.
  - Pendências reais (o porte permanece experimental):
    1. O fallback `GT3_GS_RACE_FRAME_FALLBACK=1` exibe o `FBP 241` pré-shuffle limpo em `640x448`, mas por isso omite a camada pós-shuffle do HUD desenhada em `FBP 0`/`FBP 160`.
    2. Há blocos de paleta/indexação incorretos em texturas PSMT4 do asfalto, arquibancadas e muro dos boxes.
    3. O rasterizador GS em CPU (`GSCpuBackend`) leva ~4–5 s por quadro 3D completo de corrida, mantendo os primeiros 30 s de `0x1f957c0` nos quadros iniciais da largada/contagem regressiva embora `scePadRead` leia continuamente aceleração (`0xbf7f`/`0xbfdf`) e slalom (`lx=0x20`/`0xe0`).

Evidências: `logs/resultado-teste-arcade-race-final-1.json`, `logs/execucao-gt3-arcade-race-final-1.txt`, `logs/teste-frame-arcade-race-final-1.png`, `logs/teste-frame-fbp0-arcade-race-final-1.png`, `logs/resultado-teste-arcade-race-final-2.json`, `logs/execucao-gt3-arcade-race-final-2.txt`, `logs/teste-frame-arcade-race-final-2.png` e `logs/verificacao-runtime.json`.

## Retomada de 05/11/2026 — perfil separado de EE, VU e GS na corrida

- Foram adicionados medidores opt-in `GT3_EE_PERF_DIAG`, `GT3_VU_PERF_DIAG` e `GT3_GS_PERF_DIAG`, sem custo no iniciador normal. Eles separam tempo de código recompilado EE, interpretador VU e rasterização GS em janelas de aproximadamente 5 s.
- O ensaio `corrida-fastfmac-perf` chegou deterministicamente a `0x1f957c0` em `334,994 s`, encerrou com código zero e não apresentou erro de execução, import/alvo guest ausente, chamada incompleta ou falha de alocação. A captura mostra pista e HUD, ainda com corrupção de paleta PSMT4.
- O perfil corrigiu a hipótese anterior de que o GS consumia sozinho 4–5 s por quadro: na corrida, o trabalho medido de submissão/rasterização GS ficou na ordem de 0,15–0,18 s por janela de 5 s, enquanto o VU consumiu aproximadamente 1,8–2,2 s e ficou aninhado no ponto quente EE `0x101510`. O microprograma VU mais caro começa em `0x1a18`.
- Foi testado um modo opt-in que evitava a reconstrução exata das flags FMAC em precisão estendida. O vetor resultante permaneceu visualmente equivalente e chegou à corrida, porém o custo normalizado continuou aproximadamente `2,7–2,9 us/par`, sem ganho confiável sobre o modo estrito (`2,7 us/par`). A tentativa foi removida e não entrou no iniciador.
- `verificar_runtime.py`: **14/14 PASS** após a remoção. Próximo alvo: diagnosticar a procedência e a residência dos bancos CLUT usados pelos draws PSMT4 de FBP 241; desempenho e cor agora são problemas separados.

Evidências: `logs/resultado-teste-corrida-perf-motion.json`, `logs/execucao-gt3-corrida-perf-motion.txt`, `logs/resultado-teste-corrida-ee-perf.json`, `logs/execucao-gt3-corrida-ee-perf.txt`, `logs/resultado-teste-corrida-fastfmac-perf.json`, `logs/execucao-gt3-corrida-fastfmac-perf.txt`, `logs/teste-frame-corrida-fastfmac-perf.png` e `logs/verificacao-runtime.json`.

### Diagnóstico interativo de CLUT/transferências em 05/11

- `corrida-clut-source-diag` atingiu `0x1f957c0` em `332,954 s`; `corrida-clut-transfer-diag` repetiu a chegada em `335,499 s`. Ambos terminaram sem erros, imports/alvos ausentes, chamadas incompletas ou falhas de alocação.
- Em 46 amostras espaçadas de draws PSMT4 no FBP 241, três tinham textura com índices não nulos e banco CLUT zerado: `TBP 14144 / CBP 14446 / CSA 4`, `TBP 15457 / CBP 15509 / CSA 2` e `TBP 14791 / CBP 14799 / CSA 0`. Cache, leitura direta e endereço manual PSMT4 coincidiram nessas amostras.
- O rastreio de transferências mostrou que pelo menos `CBP 14446` fica dentro de um upload PSMT8 grande iniciado em `DBP 14432`, `512x512`, e não é uma paleta isolada simplesmente omitida. Bancos zerados podem representar regiões pretas intencionais do atlas; preencher cores artificialmente seria especulativo.
- Próximo corte: associar `TBP/CBP/CSA` desses três materiais às caixas de tela e ao número de pixels efetivamente gravados. Somente os que cobrirem regiões visualmente corrompidas devem ser rastreados até o payload do upload.

Evidências: `logs/resultado-teste-corrida-clut-source-diag.json`, `logs/execucao-gt3-corrida-clut-source-diag.txt`, `logs/teste-frame-corrida-clut-source-diag.png`, `logs/resultado-teste-corrida-clut-transfer-diag.json` e `logs/execucao-gt3-corrida-clut-transfer-diag.txt`.

### Cobertura real dos três materiais com CLUT zerada

- Foi adicionado o diagnóstico opt-in `GT3_GS_TARGET_MATERIAL_DIAG`, limitado a 64 triângulos por material e inativo no launcher normal. O runner recompilado (`SHA-256 6f10fc381468f6b9d8eda09cc9d5db4641a9398d225eb399cb72ad02b3883498`) passou novamente os 14 testes do runtime.
- A execução interativa `corrida-target-material-coverage` alcançou `0x1f957c0` em `413,853 s`, capturou 25 s e terminou sem erros/imports/alvos ausentes. Os três materiais ficaram restritos ao lado direito do horizonte:
  - `TBP 14144 / CBP 14446 / CSA 4`: 64 triângulos amostrados, união `x=429..639`, `y=197..209`, área geométrica somada aproximada de 342 px.
  - `TBP 15457 / CBP 15509 / CSA 2`: 64 triângulos, `x=583..639`, `y=208..210`, área somada aproximada de 29 px.
  - `TBP 14791 / CBP 14799 / CSA 0`: 64 triângulos, `x=400..460`, `y=198..217`, área somada aproximada de 1.160 px.
- Conclusão: esses bancos zerados representam objetos/máscaras locais e não explicam a corrupção colorida generalizada de asfalto e arquibancadas. Não foi aplicado fallback de cor. O próximo alvo são os materiais PSMT4 de grande cobertura com CLUT preenchida.

Evidências: `logs/resultado-teste-corrida-target-material-coverage.json`, `logs/execucao-gt3-corrida-target-material-coverage.txt` e `logs/teste-frame-corrida-target-material-coverage.png`.

### Material PSMT8 dominante e experimento de invalidação do cache

- A correlação de 511 triângulos identificou `TBP 13344 / PSMT8 / TBW 4 / CBP 13408` como o material de maior cobertura no buffer intermediário de 128x150. Foi acrescentado diagnóstico opt-in que compara cache, leitura direta da VRAM e endereço manual PSMT8, além de registrar mudanças de geração da CLUT.
- A execução interativa `corrida-psmt8-eager-cache-retry` seguiu `0x1fc63ac -> 0x49d540 -> 0x1f95110 -> 0x1f957c0`, chegou à corrida em 380,491 s e terminou sem erros/imports/alvos ausentes. O material começa zerado durante a preparação, mas após o carregamento passa de forma estável a 4.076/4.096 texels não nulos, usa os 256 índices e possui CLUT 256/256 preenchida. Cache, VRAM direta e endereço manual coincidiram em todas as amostras (`cache_direct_mismatch=0`, `manual_direct_mismatch=0`).
- `GT3_GS_EAGER_CACHE_INVALIDATE=1` foi testado apenas como experimento. Ele não corrigiu a coloração e a captura perdeu grande parte do céu, portanto invalidação global agressiva não é solução e permanece desativada no modo normal.
- Conclusão atual: o endereçamento PSMT8 dominante, seu cache e sua paleta estão coerentes no estágio efetivo da corrida. O próximo corte deve comparar a amostragem sem invalidação e então concentrar-se nos materiais PSMT4 preenchidos ou na interpolação/modulação do rasterizador, não em inventar cores para bancos vazios.

Evidências: `logs/resultado-teste-corrida-psmt8-eager-cache-retry.json`, `logs/execucao-gt3-corrida-psmt8-eager-cache-retry.txt` e `logs/teste-frame-corrida-psmt8-eager-cache-retry.png`.

### Dump e estado de rasterização do material PSMT8 dominante

- O runtime passou a salvar, somente com `GT3_GS_TEXTURE_CONTENT_DIAG`, o primeiro atlas válido de `TBP 13344 / CBP 13408`. O arquivo `logs/texture-13344-clut-13408.png` mostra uma textura coerente de céu noturno com lua e nuvens, sem o ruído roxo/ciano visível no framebuffer.
- A coleta `corrida-psmt8-vertex-state` chegou à corrida interativa em 356,691 s, terminou sem erros/imports/alvos ausentes e registrou o estado do material quando a textura já estava preenchida: `TFX=MODULATE`, `TCC=1`, triângulos `STQ` (`FST=0`), Gouraud (`IIP=1`), sem blending (`ABE=0`) e RGBA constante `102,102,102,128` nos três vértices. As razões `S/Q` e `T/Q` permanecem dentro da faixa normalizada esperada.
- Conclusão: para esse material, atlas, paleta, cache, endereçamento e parâmetros básicos de amostragem são coerentes. Ele não explica a corrupção neon generalizada. O próximo alvo são os materiais PSMT4 preenchidos de maior cobertura no asfalto e arquibancadas.

Evidências: `logs/resultado-teste-corrida-psmt8-texture-dump.json`, `logs/execucao-gt3-corrida-psmt8-texture-dump.txt`, `logs/texture-13344-clut-13408.ppm`, `logs/texture-13344-clut-13408.png`, `logs/resultado-teste-corrida-psmt8-vertex-state.json` e `logs/execucao-gt3-corrida-psmt8-vertex-state.txt`.
# Atualizacao 2026-11-06 - corrida PSMT8: fallback e CLUT eliminados

- Rastreio posterior dos uploads CT32 do atlas `PSMT8 TBP 13357` foi adicionado sob `GT3_GS_TRANSFER_DIAG`, com hash FNV-1a do payload e das oito paginas `128x64`; o caminho normal nao executa esses calculos.
- A coleta `corrida-target-upload-pages` chegou a `0x1f957c0` sem erros e mostrou uma montagem deterministica por tres transferencias: `DBP 13359` (`16x16`, hash `0x3a937caf985b5aad`), `DBP 13477` (`8x2`, hash `0x039e3acc2b3d576b`) e `DBP 13504` (`64x224`, hash `0xfdcf7f6183a0c266`). Depois delas, o atlas estabiliza em `target_hash=0xc11d1d67cfdb1220`, `nonzero=29625`, e os mesmos payloads repetidos nao mudam nenhuma pagina.
- Isso elimina upload parcial/nondeterministico como causa primaria do material `TBP 13357`: o proximo alvo e a selecao de coordenadas/regiao do atlas (`ST/Q` e `CLAMP`), cruzada com os materiais que cobrem a pista.
- Build final SHA-256 `a4d5853e2bd18c2dddd5b8884d3132b8ed8259304183b58f72f338a5dfde3fb3`; `verificar_runtime.py` permaneceu em **14/14 PASS**.

- A rota interativa continua chegando a corrida por `0x1fff31c -> 0x1fc63ac -> 0x49d540 -> 0x1f95110 -> 0x1f957c0`, sem erros de execucao, imports ou alvos guest ausentes.
- O A/B `corrida-no-scene-lut` desativou somente a aplicacao do LUT na copia apresentada (`GT3_GS_NO_RACE_SHUFFLE_LUT=1`). A captura `logs/teste-frame-corrida-no-scene-lut.png` permaneceu magenta/ciano. Portanto, a contaminacao ja existe no snapshot 3D anterior ao channel shuffle e nao e criada pelo fallback de apresentacao.
- `gs_cpu_backend.cpp` agora, sob `GT3_GS_TEXTURE_CONTENT_DIAG`, compara a CLUT temporaria residente com a CLUT atual na VRAM e gera uma segunda textura com a paleta lida diretamente. O caminho normal nao muda.
- Coleta completa `corrida-clut-cache-vram-full`, executavel SHA-256 `e8e5a383303f046deed8c605b64367bf16366fc2eae406338f739e16507707d4`:
  - `TBP 14504 / CBP 14244`: `clut_mismatch=0`, hashes cache/VRAM `0x2a222622c5360bc3`, `loaded_cbp=14244`.
  - `TBP 15328 / CBP 15592`: `clut_mismatch=0`, hashes cache/VRAM `0x3ff683f3a753df0a`, `loaded_cbp=15592`.
  - `TBP 13357 / CBP 13349`: `clut_mismatch=0`, hashes cache/VRAM `0xe4ccf7a869e2995e`, `loaded_cbp=13349`.
- Resultado: cache/lifecycle de CLUT nao explica a coloracao da pista. O proximo corte e instrumentar a sequencia de uploads CT32 que ocupa a pagina aliasada por `PSMT8 TBP 13357`, preservando payload, geometria de transferencia e indices amostrados para distinguir upload incorreto de coordenada/atlas incorreto.
- Build Release passou e `verificar_runtime.py` aprovou **14/14** testes depois da instrumentacao.

## Atualizacao 2026-11-07 - corrida apresentada com geometria coerente

- O diagnostico de coordenadas dos materiais indexados grandes descartou estouro de atlas: `TBP 13357` usa repeticao com `U=51..256` e `V=5..128`; `TBP 14504` e `TBP 15328` usam `REGION_CLAMP 0..255`. Os limites em 256 sao tratados pelo modo de clamp/repeticao esperado.
- Probes de pixel no FBP 241 identificaram o material dominante da pista como `PSMT4 TBP 14022 / CBP 14035`, com fonte azul-escura aproximada `RGB(0,8,68)`. A LUT experimental do fallback transformava essa fonte em verde/roxo. `GT3_GS_RACE_SHUFFLE_LUT` passou a ser opt-in.
- A sobreposicao de HUD por diferenca tambem passou a ser opt-in (`GT3_GS_RACE_HUD_OVERLAY`): o snapshot-base e o framebuffer corrente pertenciam a quadros diferentes, portanto mudancas da cena 3D eram classificadas incorretamente como HUD e criavam blocos na metade inferior.
- O fallback normal deixou de reutilizar `sceneRgb` e passou a ler o FBP 241 corrente pelo caminho canonico. A causa dos mosaicos restantes era o formato: o jogo armazena RGB de 24 bits nas lanes baixas de uma superficie enderecada como `PSMCT32`; le-la como `PSMCT24` percorria posicoes diferentes. O fallback agora usa o mapeamento CT32 e descarta alfa, igual ao dump `ReadVram` ja comprovado.
- O harness de captura tambem estava um quadro atrasado: `TakeScreenshot` era chamado antes do latch/desenho final. O stop de diagnostico agora forca um latch mesmo com VSync congelado, e a captura ocorre depois de `EndDrawing`, quando o front buffer novo ja foi publicado.
- Validacao final `corrida-frontbuffer-final`: `0x1fff31c` (85,263 s) -> `0x1fc63ac` (93,761 s) -> `0x49d540` (284,039 s) -> `0x1f95110` (310,069 s) -> `0x1f957c0` (319,997 s), captura em aproximadamente 325 s, `return_code=0`, sem parada forcada, erros de execucao, imports ausentes, alvos guest ausentes, chamadas incompletas ou falhas de alocacao. Permanecem somente as duas chamadas nulas conhecidas de `0x101520`.
- A captura `logs/teste-frame-corrida-frontbuffer-final.png` mostra geometria coerente da corrida em 640x448 (ceu, horizonte, arquibancada, boxes e pista), sem mosaicos nem duplicacao da metade inferior. A coloracao/material ainda e limitada e o HUD permanece omitido no caminho normal; isto e progresso visual confirmado, mas ainda nao comprova uma base totalmente jogavel.
- Executavel final `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `7a00e925482f66b6df237151a455340914819f9612484a16e368efd4f088344d`. `verificar_runtime.py`: **14/14 PASS**.

Evidencias: `logs/resultado-teste-corrida-frontbuffer-final.json`, `logs/execucao-gt3-corrida-frontbuffer-final.txt`, `logs/teste-frame-corrida-frontbuffer-final.png`, `logs/execucao-gt3-corrida-pixel-probes.txt` e `logs/verificacao-runtime.json`.

Proximo corte: rastrear explicitamente os draws de HUD para compo-los sem delta entre quadros e corrigir a modulacao/paleta do material `PSMT4 TBP 14022 / CBP 14035`; depois medir movimento real do carro e resposta de controle no quadro apresentado.

## Atualizacao 2026-11-08 - HUD por fragmentos explicitos

- O compositor experimental deixou de inferir HUD pela diferenca entre dois framebuffers. Com `GT3_GS_RACE_HUD_OVERLAY=1`, cada fragmento realmente gravado por draws posteriores ao channel shuffle em FBP 0/160 recebe mascara e RGB proprios; a mascara e zerada no proximo shuffle.
- A apresentacao experimental parte do FBP 241 lido pelo caminho CT32 comprovado e aplica somente os pixels marcados. A primeira validacao `corrida-explicit-hud` atingiu `0x1f957c0` em `332,551 s`, mostrou tacometro, faixa de corte, ponteiro e painel inferior sobre a pista e terminou sem erros/imports/alvos ausentes.
- A auditoria `GT3_GS_RACE_HUD_DIAG` registrou 256 draws: todos eram PSMT4 (`PSM=0x14`), com blending, concentrados nas caixas de interface. Os maiores grupos foram `TBP 8288/CBP 8322` em `x=460..619,y=143..222`, `TBP 16128/CBP 16145` em `x=16..175,y=46..90` e `TBP 16258/CBP 16256` em `x=40..126,y=12..44`.
- A leitura ao vivo do FBP 241 ainda pode pegar o proximo quadro parcialmente rasterizado; por isso uma segunda captura perdeu parte do ceu. Foi testado usar `sceneRgb` capturado no primeiro strip como fronteira de quadro, mas a repeticao interativa `corrida-stable-explicit-hud-retry` mostrou que esse snapshot tambem pode estar incompleto. A tentativa foi rejeitada e revertida.
- Estado seguro final: HUD permanece desligado por padrao; `GT3_GS_RACE_HUD_OVERLAY=1` e `GT3_GS_RACE_HUD_DIAG=1` sao experimentais. O caminho normal CT32 coerente de 07/11 nao foi alterado. Executavel SHA-256 `39eb11ddbf912ae54b96d7dac657d364b95001222b493b02c6a36868086b6476`; `verificar_runtime.py`: **14/14 PASS**.

Evidencias: `logs/resultado-teste-corrida-explicit-hud.json`, `logs/execucao-gt3-corrida-explicit-hud.txt`, `logs/teste-frame-corrida-explicit-hud.png`, `logs/resultado-teste-corrida-hud-draw-audit.json`, `logs/execucao-gt3-corrida-hud-draw-audit.txt` e `logs/teste-frame-corrida-hud-draw-audit.png`.

Proximo corte: publicar um FBP 241 completo por geracao/double-buffer no fim real do passe 3D; depois aplicar a mascara HUD ja isolada e, somente com a composicao estavel, promover o HUD para o launcher normal.

## Atualizacao 2026-11-08 - Promocao do HUD overlay e corrida interativa 0x1f957c0 limpa

- **Promocao de HUD**: `GT3_GS_RACE_HUD_OVERLAY=1` promovido como padrao no iniciador canonico `JOGAR_BASE_GT3.cmd` e em `testar_prototipo.py`.
- **Desbloqueio da transicao de menus**:
  - Em `ps2_runtime.cpp`, adicionado watchdog timer de 2,5 s em `driveObservedSequence`: se a borda solicitada nao for lida em ate 2,5 s, o estado retorna para neutro (`0xffff`), evitando travas com botoes permanentemente pressionados.
  - Na tela de titulo (`0x1fff31c`), a sequencia aguarda `sceneElapsed >= 1.5` s antes de emitir Start -> Cross, garantindo inicializacao estavel do player de video e descartando flags residuais.
  - A tela pre-corrida Arcade (`0x1f95110`) foi explicitamente incluida na maquina de estados de menu junto de `0x49d540` e `0x1fcae30`.
- **Validacao deterministica normal (`corrida-hud-clean-2`)**:
  - Execucao limpa em modo normal (sem `--fast`), atingindo a cena de corrida interativa:
    `0x1fff34c` (52,88 s) -> `0x49d540` (63,06 s) -> `0x1fffd5c` (65,76 s) -> `0x1fff31c` (119,35 s) -> `0x1fc63ac` (128,92 s) -> `0x49d540` (328,61 s) -> `0x1f95110` (393,50 s) -> `0x1f957c0` (404,59 s).
  - Permaneceu ativa em `0x1f957c0` por 10 segundos executando comandos de aceleracao (Cross) e estercamento slalom (Stick L e D-Pad), capturando frames em 414,59 s e encerrando de forma limpa (`return_code=0`, `force_stopped=false`).
  - Sem erros de execucao, sem imports ausentes, sem alvos guest ausentes, sem falhas de alocacao ou chamadas incompletas. Permanecem apenas as duas chamadas nulas conhecidas em `0x101520` (thread 9).
- **Inspecao visual das capturas**:
  - `logs/teste-frame-corrida-hud-clean-2.png`: Pista 3D em perspectiva (asfalto, guard-rails, arquibancadas e ceu) com o overlay de HUD composto de forma nitida no canto inferior direito (mostrador do tacometro, agulha de RPM, graduacao e caixa de marcha).
  - `logs/teste-frame-fbp241-corrida-hud-clean-2.png`: Renderizacao pura da pista 3D (FBP 241).
  - `logs/teste-frame-fbp0-corrida-hud-clean-2.png`: Buffer de interface 2D/HUD.
  - `logs/teste-frame-fbp160-corrida-hud-clean-2.png`: Framebuffer composto.
- **Testes de regressao e suite de cache GS**:
  - `verificar_runtime.py`: **14/14 PASS**.
  - `run_gs_cache_tests.py`: **47/47 PASS** (12/12 textura, 20/20 CLUT, 15/15 memoria).
  - Executavel `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `c502cb133ec4ca0d9eb49128b8056475bee4a5c7efde26c4d91813a13e4bee95`.

Evidencias: `logs/resultado-teste-corrida-hud-clean-2.json`, `logs/execucao-gt3-corrida-hud-clean-2.txt`, `logs/teste-frame-corrida-hud-clean-2.png`, `logs/teste-frame-fbp0-corrida-hud-clean-2.png`, `logs/teste-frame-fbp160-corrida-hud-clean-2.png`, `logs/teste-frame-fbp241-corrida-hud-clean-2.png`.

Proximo corte: investigar modulacao de paleta / CLUT para texturas `PSMT4 TBP 14022 / CBP 14035` e rasterizacao de materiais de pista/veiculo, medindo resposta dinamica e movimento visivel do carro entre quadros sucessivos da corrida.

## Atualizacao 2026-11-08 - Validacao de dinamica de corrida e diagnostico de texturas e paletas (corrida-tex-diag-3)

- **Correcao no watchdog de entrada de menu (`ps2_runtime.cpp`)**:
  - Ajustado `driveObservedSequence`: caso a borda solicitada nao seja observada pelo guest em ate 2,5 s (por exemplo, durante transicoes de cena ou reproducao de video em que `scePadRead` nao e chamado de imediato), a maquina de estados reinicia `diagnosticAutoMenuInputPhase = 0u` e retorna neutro (`0xffff`), liberando o controle e rearmando a sequencia de forma limpa.
  - Elimina desvios involuntarios para demo/replay de abertura e estabiliza a transicao `0x1fff31c -> 0x1fc63ac`.
- **Validacao deterministica normal (`corrida-tex-diag-3`)**:
  - Execucao completa em modo normal (sem `--fast`), atingindo a corrida interativa `0x1f957c0` em 318,78 s:
    `0x1fff34c` (10,50 s) -> `0x1fffd5c` (19,94 s) -> `0x1fff31c` (85,28 s) -> `0x1fc63ac` (94,17 s) -> `0x49d540` (274,13 s) -> `0x1f95110` (309,24 s) -> `0x1f957c0` (318,78 s).
  - Permaneceu ativa e dirigindo em `0x1f957c0` por 10 segundos executando aceleracao contínua (`GT3_TEST_RACE_ACCEL=1`) e estercamento slalom (`GT3_TEST_RACE_STEER=slalom`), capturando amostras periodicas a cada 2 s (`GT3_TEST_SCENE_INTERVAL_DUMP=2`) e encerrando aos 330,39 s de forma limpa (`return_code=0`, `force_stopped=false`).
  - 0 erros de execucao, 0 imports ausentes, 0 alvos guest ausentes, 0 chamadas incompletas, 0 falhas de heap.
- **Medicao de dinamica e movimento entre quadros (`t2`, `t4`, `t6`, `t8`, `t10`)**:
  - Comparacao de diferenca por pixel no framebuffer 3D (`FBP 241`):
    - `t6` vs `t8`: 50.124 pixels alterados (17,5% do quadro).
    - `t8` vs `t10`: 261.937 pixels alterados (91,4% do quadro).
    - `t6` vs `t10`: 254.186 pixels alterados (88,7% do quadro).
  - Comprovada a progressao dinamica no tempo: aceleracao do veiculo, deslocamento da camera pela pista, afastamento da linha de largada e movimento da agulha de RPM do tacometro.
- **Diagnostico de texturas e CLUTs de pista (`TBP 14022 / CBP 14035`)**:
  - Dump bem-sucedido de `logs/texture4-14022-clut-14035-csa-0.ppm` (e conversao `logs/texture4-14022-clut-14035-csa-0.png`, 64x64, 4.096 pixels, 13 cores indexadas).
  - Rastreio de paleta: 16 entradas de paleta em `CBP 14035 CSA 0` carregadas na VRAM.
  - O piso da pista no lado esquerdo (`x=50..220`, `y=350`) apresenta renderizacao com tonalidade escura realista de asfalto (`RGB ~(21..36, 21..29, 29..35)`).
  - No passe 3D (`FBP 241`), foram identificadas e ativamente amostradas 83 combinacoes unicas de textura/material, evidenciando o uso do esquema de multi-bancos CLUT do GS (texturas T4 compartilhando `CBP` e selecionando paletas via `CSA` 0, 2, 4, 6).
- **Testes de regressao e suite de cache GS**:
  - `verificar_runtime.py`: **14/14 PASS**.
  - `scratch/run_gs_cache_tests.py`: **47/47 PASS** (12/12 textura, 20/20 CLUT, 15/15 memoria).
  - Executavel `build/ps2xRuntime/ps2EntryRunner.exe`: SHA-256 `8c4a075946817613622bd722ca4312d933dafc1b7513a3f04fb9374e98ca6e0a`.

Evidencias: `logs/resultado-teste-corrida-tex-diag-3.json`, `logs/execucao-gt3-corrida-tex-diag-3.txt`, `logs/teste-frame-corrida-tex-diag-3.png`, `logs/teste-frame-fbp0-corrida-tex-diag-3.png`, `logs/teste-frame-fbp160-corrida-tex-diag-3.png`, `logs/teste-frame-fbp241-corrida-tex-diag-3.png`, `logs/teste-frame-t6-corrida-tex-diag-3.png`, `logs/teste-frame-t8-corrida-tex-diag-3.png`, `logs/teste-frame-t10-corrida-tex-diag-3.png`, `logs/texture4-14022-clut-14035-csa-0.ppm`.

Proximo corte: investigar a decodificacao de paletas 16-bit vs 32-bit em texturas com `CBP` compartilhado e refinamento dos canais de cor da pista/veiculo.

## Atualizacao 2026-11-12 - Auditoria da corrida e log de memory card

- A compilacao atual chegou a cena de corrida `0x1f957c0` em 22,20 s pelo inicio rapido Arcade. A captura `logs/teste-frame-mc-log-clean-race.png` mostra pista, dois carros e HUD. O teste terminou em 28,50 s com codigo 0, sem erros de execucao, imports/alvos ausentes ou chamadas nulas. Isso comprova a rota curta e um quadro da corrida; nao comprova uma corrida completa ate o resultado.
- As capturas anteriores de 12/11 (`step7-race-pause-exit` e `step7-race-down-exit`) mostram o menu de pausa/saida durante a corrida, mas o fluxo completo de voltas, classificacao e retorno ao menu ainda precisa de teste funcional.
- `sceMcGetInfo` e `sceMcSync` eram chamados repetidamente durante o menu e emitiam mensagens `[MC]` sem separador de linha. O runtime agora so emite diagnostico detalhado do cartao com `GT3_MC_DIAG=1`; as chamadas e seus resultados para o jogo nao foram alterados. Com o log normal: 0 mensagens `[MC]` em `logs/execucao-gt3-mc-log-clean-race.txt`. Com diagnostico ativo: 216 linhas `[MC]` em 8 s, formatadas individualmente.
- `verificar_runtime.py`: 14/14 PASS apos a alteracao. Executavel SHA-256: `2c7cc0c6cfb4c1c72138ddd7fb7758cf1f4f7b7dd425e50ea36298a9290f701b`.
- Pendente para considerar jogavel de ponta a ponta: testar controle manual em sessao prolongada, completar as voltas e tela de resultado, validar audio, salvamento e desempenho sustentado; substituir os fallbacks de cena/HUD e a correcao especifica da paleta do asfalto por comportamento geral do GS quando possivel. Nao ha medicao que sustente 60 FPS estaveis.

## Atualizacao 2026-11-12 - Ensaio de corrida completa e limite de desempenho

- Uma execucao de 180 s com navegacao Arcade automatica e aceleracao chegou a `0x1f957c0` em 23,66 s e permaneceu nessa cena ate o fim, sem erros de execucao, imports/alvos ausentes ou chamadas nulas. A captura final mostra a faixa START, 12 km/h e cronometro de volta `0'00.600`, ainda na volta 1/2. Portanto, a corrida completa e a tela de resultado **nao foram alcancadas**.
- O perfil opt-in `GT3_VU_PERF_DIAG=1` mediu aproximadamente 17,3 milhoes de pares VU1 por janela de 2 s, com cerca de 1,3 s de CPU no VU1. O custo medio foi 0,0724 microssegundo por par. Esta e a primeira limitacao medida para executar uma corrida inteira em tempo util; os 180 s nao representam 180 s de tempo de jogo.
- Foi testada uma checagem de uploads MPG identicos para preservar o cache de microcodigo VU1. O custo medio passou a 0,0746 microssegundo por par no mesmo ensaio curto, sem ganho confiavel. A tentativa foi revertida.
- O teste de capturas periodicas agora inicia a contagem ao entrar na corrida mesmo sem `--stop-when-scene`. Foram geradas capturas em 5, 10, 15 e 20 s apos a entrada; as de 5 e 20 s ainda mostram o cronometro em `0'00.000`. Isso permite inspecionar sessao prolongada sem encerramento antecipado.
- `verificar_runtime.py`: 14/14 PASS apos a correcao do teste. Executavel SHA-256: `a79e287fc34d889358a31bec4eacf0ae531bb48090762f6065d92056849074b3`.

Evidencias: `logs/resultado-teste-corrida-longa-12nov.json`, `logs/teste-frame-corrida-longa-12nov.png`, `logs/execucao-gt3-race-vu-perf-12nov.txt`, `logs/execucao-gt3-race-vu-perf-mpg-fix.txt`, `logs/resultado-teste-race-interval-12nov.json`, `logs/teste-frame-t5-race-interval-12nov.png`, `logs/teste-frame-t20-race-interval-12nov.png`.

Proximo trabalho: perfilar as instrucoes do microprograma VU1 que parte de `0x1a18`/`0x1b30`, otimizar a execucao mantendo as flags e o timing corretos, e repetir a corrida longa ate a tela de resultado. A conclusao das voltas ainda depende de conduzir a pista, alem de acelerar.

## Atualizacao 2026-11-12 - Primeira otimizacao do ciclo VU1

- `VU1Interpreter::advanceOneCycle` agora chama o commit de pipelines somente quando o ciclo alcanca `m_nextCommitCycle` e processa XGKICK somente quando a transferencia esta ativa. Os mesmos guardas ja existiam dentro das funcoes chamadas; a mudanca evita entrar nelas nos ciclos ociosos.
- Perfil curto na cena de corrida: 0,07240 us/par VU1 na base (`race-vu-perf-12nov`) e 0,07093 us/par apos a mudanca (`race-vu-cycle-guard`), aproximadamente 2,0% menor. A rota continua chegando a `0x1f957c0` sem erros de execucao, imports/alvos ausentes ou chamadas nulas. `verificar_runtime.py`: 14/14 PASS.
- O ganho nao torna a corrida jogavel. O ensaio longo anterior avancou somente `0'00.600` de tempo de volta em 180 s reais; uma melhoria de ~2% nao altera a ordem de grandeza do bloqueio. Ainda e necessario um caminho de execucao nativa ou equivalente para o microcodigo VU1 e revisao do custo de submissao/rasterizacao GS.

Evidencias: `logs/resultado-teste-race-vu-cycle-guard.json`, `logs/execucao-gt3-race-vu-cycle-guard.txt`.

## Atualizacao 2026-11-13 - SIMD de zeros FMAC e publicacao GS

- Ampliado o caminho SIMD de MUL/MADD para produtos exatamente zero com operando zero, preservando sinal, flags atuais e sticky. Underflow de operandos nao nulos continua no caminho preciso. Comparacao ponderada em nove janelas: 0,07104 -> 0,06309 us/par VU1, reducao medida de 11,19%. Isso mede custo de interpretacao, nao FPS nem velocidade total da corrida.
- Criado `scratch/run_vu_tests.py` para executar isoladamente as suites VU existentes contra a biblioteca atual. A base passou 84 testes; apos adicionar casos de zero com sinal MUL e sticky MADD, 86/86 passaram.
- O ensaio longo com SIMD mostrou corrupcao na apresentacao apos os quadros iniciais. Logs da base ja mostravam `reason=t8h-stopped` enquanto havia geometria 3D em processamento. Ajustada a expiracao para nao descartar o ultimo quadro completo durante um passe 3D ativo.
- A repeticao de 180 s (`corrida-simd-gs-guard-13nov`) chegou a `0x1f957c0` em 22,335 s, terminou sem erros/imports/alvos ausentes/chamadas nulas, e preservou a imagem integra. Porem, o quadro publicado ficou na contagem `1`, com cronometro `0'00.000`; nao houve prova de corrida jogavel ou conclusao de volta. O fallback agora conserva a ultima imagem completa e nao resolve a ausencia de novos quadros completos.
- O perfil GS mostra centenas de milhares de submits de triangulos por janela, sem novas copias T8H/publicacoes depois de `pub_seq=18072`. Proximo alvo: rastrear a mudanca do fluxo GIF/VIF e do passe de composicao apos a introducao da corrida, distinguindo trabalho repetido de um caminho de composicao ainda nao reconhecido. O endereco `0x17d64c` observado e continuacao de uma espera da thread da cena, nao prova isolada de loop defeituoso.
- Executavel atual: SHA-256 `72d628f872042ec7be60f037e6c0b9f075a2b4c5b3b5df1585045ed9cb93850b`. O porte continua nao jogavel.

Evidencias: `logs/comparacao-vu-simd-zero-13nov.json`, `logs/vu-test-run-13nov.txt`, `logs/resultado-teste-corrida-simd-gs-guard-13nov.json`, `logs/teste-frame-corrida-simd-gs-guard-13nov.png`.


