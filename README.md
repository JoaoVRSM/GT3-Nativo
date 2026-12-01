# Gran Turismo 3: A-Spec — Port Nativo Windows & Modo Online (PS2Recomp)

> **Status do Projeto:** 🚧 **Em Desenvolvimento** (WIP)

Port nativo para Windows do **Gran Turismo 3: A-Spec (PAL `SCES-50294`)** construído com recompilação estática MIPS-para-C++ (`PS2Recomp`), renderizador GS/VU1 JIT x64, áudio SPU2 em tempo real, tradução PT-BR e um **Hub Online completo (i.LINK Lockstep + Paddock 3D)**.

---

## O que já está implementado (em evolução contínua)

- **Port Nativo PS2Recomp (`PS2Recomp/`):**
  - Recompilação estática do executável do PS2 para C++ com runtime dedicado (`ps2_runtime`, `ee_scheduler`, stubs de kernel/IOP/Memory Card).
  - Decodificação de vídeo `.PSS`/`.IPU` via hardware IPU (`BDEC`/`IDEC`), áudio SPU2/WASAPI 48 kHz e suporte a gamepads (XInput / DirectInput / DualSense).
  - VU1 x64 JIT e otimizações no backend do Graphics Synthesizer.
- **Modo Online & Paddock 3D (`online/` e `PS2Recomp/ps2xRuntime/include/ps2_online_overlay.h`):**
  - Servidor multiplayer Python + SQLite (`online/server.py`, `online/db.py`) com contas, créditos online, lobbies públicos/privados, apostas, campeonatos, ranking ELO, lista de amigos e chat.
  - Ponte de rede i.LINK (`ps2_ilink_net.h`) para corridas sincronizadas entre jogadores.
  - Interface nativa no jogo inspirada no **GT7 / PS5** com Concessionária e Garagem em **3D em tempo real** usando os modelos `.gt3m` extraídos da cópia local do jogo (`ferramentas/extrair_carros_online_3d.py`).
- **Tradução PT-BR (`traducao_ptbr/`):**
  - Scripts de extração, tradução e empacotamento de textos e texturas de menus.

---

## Requisitos para compilar / executar

Este repositório **não inclui** a ISO comercial do jogo nem binários compilados (`.exe`, `GT3.VOL`, `.gt3m`). Para rodar localmente você precisa:

1. Possuir sua própria cópia de **Gran Turismo 3: A-Spec (PAL v1.00 `SCES-50294`)** em `jogo/disco/`.
2. Extrair os arquivos com `preparar_iso.py` e compilar o runtime com `recompilar_runtime.py`.
3. Opcionalmente extrair os modelos 3D da concessionária para o Hub Online com `ferramentas/extrair_carros_online_3d.py`.

---

## Documentação técnica

Consulte [LEIA-ME.md](LEIA-ME.md) e [ESTADO-ATUAL.md](ESTADO-ATUAL.md) para detalhes de controles, testes e histórico técnico de desenvolvimento.
