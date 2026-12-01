"""Integracao segura com o executavel do GT3 Recompilado e a ponte i.Link UDP existente."""

from __future__ import annotations

import os
import subprocess
from pathlib import Path
from typing import Dict, List, Optional

from .config import BASE_ILINK_UDP_PORT, ROOT_DIR


def build_gt3_launch_spec(
    local_udp_port: int,
    peer_endpoints: List[str],
    room_code: str,
    user_id: str,
    gpu_scale: int = 2,
) -> Dict[str, object]:
    """Monta comando e variaveis de ambiente exatamente compativeis com JOGAR_ONLINE_GT3.cmd."""
    game_dir = ROOT_DIR / "jogo" / "1d3a9010cda8"
    exe_path = ROOT_DIR / "build" / "ps2xRuntime" / "ps2EntryRunner.exe"
    elf_path = game_dir / "core-refinado.elf"
    iso_path = ROOT_DIR / "jogo" / "disco" / "Gran Turismo 3 PAL v1.00.iso"
    overlay_dir = ROOT_DIR / "traducao_ptbr" / "overlay"
    logs_dir = ROOT_DIR / "logs"

    safe_tag = f"{room_code}_{user_id[:8]}"
    env_vars = {
        "GT3_GS_DISPLAY_HEIGHT": "448",
        "GT3_DRIVING_CONTROLS": "1",
        "GT3_NO_GAME_FALLBACKS": "1",
        "GT3_GPU_RENDER": "1",
        "GT3_GPU_SCALE": str(max(1, min(4, int(gpu_scale)))),
        "GT3_SKIP_OPENING_MOVIE": "1",
        "PS2_ISO_OVERLAY_DIR": str(overlay_dir),
        "GT3_CRASH_LOG": str(logs_dir / f"ultimo_crash_hub_{safe_tag}.log"),
        "GT3_HANG_LOG": str(logs_dir / f"ultimo_hang_hub_{safe_tag}.log"),
        "PS2_ILINK_NET": "1",
        "PS2_ILINK_PORT": str(int(local_udp_port or BASE_ILINK_UDP_PORT)),
        "PS2_ILINK_PEERS": ",".join(ep for ep in peer_endpoints if ep),
        "PS2_ILINK_LOG": "1",
        "PS2_ILINK_LOG_FILE": str(logs_dir / f"ilink_hub_{safe_tag}.log"),
    }

    return {
        "cwd": str(game_dir),
        "exe": str(exe_path),
        "args": [str(exe_path), str(elf_path), str(iso_path)],
        "env": env_vars,
        "exe_exists": exe_path.exists(),
        "elf_exists": elf_path.exists(),
        "iso_exists": iso_path.exists(),
    }


def launch_gt3_instance(
    local_udp_port: int,
    peer_endpoints: List[str],
    room_code: str,
    user_id: str,
    gpu_scale: int = 2,
) -> Dict[str, object]:
    """Dispara ps2EntryRunner.exe conectado aos peers da sala sem alterar o jogo existente."""
    spec = build_gt3_launch_spec(
        local_udp_port=local_udp_port,
        peer_endpoints=peer_endpoints,
        room_code=room_code,
        user_id=user_id,
        gpu_scale=gpu_scale,
    )
    if not (spec["exe_exists"] and spec["elf_exists"] and spec["iso_exists"]):
        return {
            "launched": False,
            "error": "Arquivos do executavel/ELF/ISO do GT3 nao encontrados neste computador.",
            "spec": spec,
        }

    Path(ROOT_DIR / "logs").mkdir(parents=True, exist_ok=True)
    proc_env = os.environ.copy()
    proc_env.update(spec["env"])  # type: ignore[arg-type]

    creationflags = 0
    if os.name == "nt":
        creationflags = getattr(subprocess, "CREATE_NEW_CONSOLE", 0)

    proc = subprocess.Popen(
        spec["args"],  # type: ignore[arg-type]
        cwd=str(spec["cwd"]),
        env=proc_env,
        creationflags=creationflags,
    )
    return {
        "launched": True,
        "pid": proc.pid,
        "local_udp_port": int(local_udp_port),
        "peers": list(peer_endpoints),
        "instructions": "No jogo, entre em: Modo Arcade -> Batalha i.LINK",
    }
