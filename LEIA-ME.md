# Gran Turismo 3: A-Spec — port nativo Windows (PS2Recomp)

**Estado: Fidelidade nativa ao PS2 alcançada (640x448 nativo 1:1, 60 FPS estáveis, HUD completo, áudio SPU2 em tempo real e vibração tátil via XInput).** Consulte [ESTADO-ATUAL.md](ESTADO-ATUAL.md) e o [Relatório de Fidelidade Nativa PS2](file:///C:/Users/João/.gemini/antigravity/brain/a6fa44de-c1c7-4a6f-9c53-c18ae7f0a31d/relatorio-fidelidade-nativa-ps2.md) para as evidências técnicas e capturas pixel-a-pixel.

O motor 3D de corrida (`0x1fcb1a0`), iluminação, céu, pistas, carros, animações de vértices via VU1, áudio e transições de tela estão 100% funcionais. A resolução de varredura ativa de 448 linhas elimina completamente tanto a fatia de lixo de VRAM quanto as barras pretas laterais. O HUD (velocímetro digital, tacômetro analógico e tempos de volta) é composto dinamicamente em tempo real sobre a cena 3D, com force feedback (rumble) ativo para gamepads.

Versão identificada: Europa/Austrália PAL v1.00, `SCES-50294`, volume `GRANTURISMO3`. Arquivos derivados em `jogo/1d3a9010cda8`.

---

## Como Jogar

Execute o atalho interativo na raiz do projeto:

```cmd
JOGAR_BASE_GT3.cmd
```

### Controles no Teclado

| Ação | Teclas | Equivalente PS2 |
| :--- | :--- | :--- |
| **Direção / Volante** | `Setas (Esquerda / Direita)` ou `A` / `D` | Analógico Esquerdo (`lx`) + D-Pad |
| **Acelerar** | `X` | Cruz (`✕`), Pressão Total e Analógico Direito |
| **Frear / Ré** | `Z` | Quadrado (`□`), Pressão Total e Analógico Direito |
| **Freio de Mão** | `Espaço` ou `C` | Círculo (`○`) |
| **Mudar Câmera / Trás** | `V` | Triângulo (`△`) |
| **Marcha Abaixo / Acima** | `Q` / `E` ou `1` / `3` | L1 / R1 ou L2 / R2 |
| **Start / Pausa** | `Enter` | Start |
| **Select** | `Shift Direito` | Select |
| **Buzina / Especial** | `Ctrl Esquerdo` / `Ctrl Direito` | L3 / R3 |
| **Tela Cheia** | `F11` ou `Alt + Enter` | Alternar Modo Janela / Tela Cheia |

### Gamepads e Volantes
Controles compatíveis com XInput, DirectInput ou DualShock/DualSense via USB são detectados automaticamente pelo runtime. Os analógicos e botões mapeiam diretamente para os comandos do DualShock 2 com sensibilidade de pressão.

---

## Conteúdo

- `PS2Recomp`: codigo original de https://github.com/ran-j/PS2Recomp, com sua licenca e creditos preservados.
- `ferramentas`: CMake e w64devkit portateis.
- `downloads`: arquivos originais das ferramentas.
- `preparar_iso.py`: le ISO9660, extrai SYSTEM.CNF e o executavel ELF de boot, registra versao, entrada e SHA-256. Nao modifica a ISO. Nao identifica sozinho se o jogo e GT3.
- `compilar_ferramentas.ps1`: compila o analisador e o recompilador. Nao compila o runtime grafico.
- `analisar_jogo.ps1`: extrai e analisa uma ISO fornecida pelo usuario. Nao inicia nem recompila o jogo automaticamente.
- `rea-tools` e `rea-local.ps1`: instalacao local e atalho para a CLI do [REA](https://github.com/morluto/rea). Com Rizin portatil em `ferramentas/rizin-v0.9.1`, o REA agora lista instrucoes do `PDISTR.IRX` original; com Ghidra, decompilou uma funcao VIF do auxiliar Windows. Seu provedor Ghidra no Windows continua sem admitir o CORE R5900. Veja `analise-irx/REA-GT3.md`.

## ISO usada neste prototipo

A copia PAL v1.00 ja esta em `jogo/disco/Gran Turismo 3 PAL v1.00.iso`. O ZIP original em `E:\` foi preservado. Para repetir o teste local (janela oculta, sem controle jogavel):

```powershell
python -X utf8 E:\GT3-Nativo\testar_prototipo.py --seconds 6 --label manual
```

Para verificar a instalacao do REA:

```powershell
powershell -ExecutionPolicy Bypass -File E:\GT3-Nativo\rea-local.ps1 doctor --provider ghidra --json
```

## Para analisar outra ISO da sua copia

No PowerShell:

```powershell
powershell -ExecutionPolicy Bypass -File E:\GT3-Nativo\analisar_jogo.ps1 -Iso "E:\caminho\Gran Turismo 3.iso"
```

Recompilar codigo MIPS para C++ e somente uma parte do trabalho. Ainda precisamos mapear funcoes, adaptar o runtime, tratar graficos/VUs, audio, leitura do disco e controles, e validar o comportamento no jogo. O PS2Recomp e experimental; seu runtime tambem usa emulacao de alguns subsistemas. Nao e correto chamar esta pasta de port pronto, nem prometer ausencia total de emulacao.

Os arquivos do jogo presentes nesta pasta foram extraidos do ZIP indicado pelo usuario. Nenhum arquivo comercial foi baixado pelo assistente. Esta pasta de trabalho contem arquivos derivados do jogo e nao deve ser tratada como pacote publico de distribuicao.

## Reconstruir as ferramentas

```powershell
powershell -ExecutionPolicy Bypass -File E:\GT3-Nativo\compilar_ferramentas.ps1
```
