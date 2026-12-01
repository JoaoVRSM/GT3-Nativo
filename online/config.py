"""Configuracoes centralizadas do sistema online do Gran Turismo 3 Recompilado."""

from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Dict, List

ROOT_DIR = Path(__file__).resolve().parent.parent
ONLINE_DIR = Path(__file__).resolve().parent
DATA_DIR = ONLINE_DIR / "data"
WEB_DIR = ONLINE_DIR / "web"
DEFAULT_DB_PATH = DATA_DIR / "gt3_online.db"
REWARDS_CONFIG_PATH = DATA_DIR / "rewards_config.json"

DEFAULT_HOST = os.environ.get("GT3_ONLINE_HOST", "0.0.0.0")
DEFAULT_PORT = int(os.environ.get("GT3_ONLINE_PORT", "8765"))
SESSION_TTL_SECONDS = 7 * 24 * 3600
ONLINE_TIMEOUT_SECONDS = 35
STARTING_CREDITS = 18000
BASE_ILINK_UDP_PORT = 13940

DEFAULT_REWARDS_TABLE = {
    "positions": {
        "1": 10000,
        "2": 7000,
        "3": 5000,
        "4": 3000,
    },
    "default": 1000,
}

DEFAULT_XP_TABLE = {
    1: 250,
    2: 180,
    3: 130,
    4: 90,
}
DEFAULT_XP_OTHER = 50

STARTER_CAR_ID = "mazda_mx5_1800"

AVATARS: List[Dict[str, str]] = [
    {"id": "helmet_red", "label": "Capacete Vermelho", "icon": "🏁", "color": "#e11d48"},
    {"id": "helmet_blue", "label": "Capacete Azul", "icon": "🏎️", "color": "#2563eb"},
    {"id": "helmet_gold", "label": "Capacete Ouro", "icon": "🏆", "color": "#d97706"},
    {"id": "helmet_green", "label": "Capacete Verde", "icon": "⚡", "color": "#059669"},
    {"id": "helmet_purple", "label": "Capacete Roxo", "icon": "🔥", "color": "#7c3aed"},
    {"id": "helmet_cyan", "label": "Capacete Ciano", "icon": "💨", "color": "#0891b2"},
]

GT3_TRACKS: List[str] = [
    "Mid-Field Raceway",
    "Trial Mountain",
    "Deep Forest Raceway",
    "Grand Valley Speedway",
    "Laguna Seca Raceway",
    "Tokyo R246",
    "Seattle Circuit",
    "Special Stage Route 5",
    "Apricot Hill Raceway",
    "Super Speedway",
    "Cote d'Azur",
    "Rome Circuit",
    "Autumn Ring",
    "Test Course",
]

GT3_TRACK_INFO: Dict[str, Dict[str, object]] = {
    "Mid-Field Raceway": {"length_m": 3562, "surface": "Asfalto", "difficulty": "Facil", "color": "#2563eb"},
    "Trial Mountain": {"length_m": 3982, "surface": "Asfalto", "difficulty": "Medio", "color": "#16a34a"},
    "Deep Forest Raceway": {"length_m": 3578, "surface": "Asfalto", "difficulty": "Medio", "color": "#15803d"},
    "Grand Valley Speedway": {"length_m": 4945, "surface": "Asfalto", "difficulty": "Dificil", "color": "#0284c7"},
    "Laguna Seca Raceway": {"length_m": 3602, "surface": "Asfalto", "difficulty": "Dificil", "color": "#d97706"},
    "Tokyo R246": {"length_m": 5117, "surface": "Urbano", "difficulty": "Medio", "color": "#e11d48"},
    "Seattle Circuit": {"length_m": 3826, "surface": "Urbano", "difficulty": "Dificil", "color": "#ea580c"},
    "Special Stage Route 5": {"length_m": 3784, "surface": "Noturno", "difficulty": "Medio", "color": "#4f46e5"},
    "Apricot Hill Raceway": {"length_m": 3863, "surface": "Asfalto", "difficulty": "Facil", "color": "#0d9488"},
    "Super Speedway": {"length_m": 2404, "surface": "Oval", "difficulty": "Facil", "color": "#dc2626"},
    "Cote d'Azur": {"length_m": 3351, "surface": "Urbano", "difficulty": "Expert", "color": "#0891b2"},
    "Rome Circuit": {"length_m": 3972, "surface": "Urbano", "difficulty": "Medio", "color": "#b91c1c"},
    "Autumn Ring": {"length_m": 2950, "surface": "Asfalto", "difficulty": "Facil", "color": "#ca8a04"},
    "Test Course": {"length_m": 10343, "surface": "Alta Velocidade", "difficulty": "Facil", "color": "#475569"},
}

QUICK_CHAT_PRESETS: List[str] = [
    "Boa corrida a todos!",
    "Estou pronto para a largada!",
    "Vamos revanche!",
    "Bela ultrapassagem!",
    "Aguardem 1 minuto, escolhendo carro.",
    "Corrida limpa sem bater!",
]

SHOP_ITEMS: List[Dict[str, object]] = [
    # Pecas e Melhorias (registradas no inventario online do piloto)
    {"id": "part_turbo_st1", "name": "Kit Turbo Estagio 1", "category": "Pecas", "price": 4500, "desc": "+45 HP de performance online"},
    {"id": "part_turbo_st2", "name": "Kit Turbo Estagio 2", "category": "Pecas", "price": 12500, "desc": "+110 HP de performance online"},
    {"id": "part_tires_soft", "name": "Pneus Racing Macios (T7)", "category": "Pecas", "price": 8500, "desc": "Aderencia maxima em curvas"},
    {"id": "part_susp_race", "name": "Suspensao Full-Customize", "category": "Pecas", "price": 16000, "desc": "Ajuste fino de pista e camber"},
    {"id": "part_weight_st2", "name": "Alivio de Peso Estagio 2", "category": "Pecas", "price": 6200, "desc": "Reducao de peso esportiva"},
    # Rodas
    {"id": "wheel_bbs_gold", "name": "Rodas BBS LM Douradas", "category": "Rodas", "price": 3200, "desc": "Estilo classico JGTC"},
    {"id": "wheel_te37_bronze", "name": "Rodas Volk TE37 Bronze", "category": "Rodas", "price": 3800, "desc": "Forjadas ultraleves JDM"},
    {"id": "wheel_oz_white", "name": "Rodas OZ Racing Rally Brancas", "category": "Rodas", "price": 2900, "desc": "Visual Rally WRC"},
    # Cosmeticos / Personalizacao
    {"id": "cosm_tag_gold", "name": "Tag Dourada A-Spec", "category": "Cosmeticos", "price": 5000, "desc": "Destaque dourado no perfil e ranking"},
    {"id": "cosm_helmet_gold", "name": "Capacete Edicao Campeao", "category": "Cosmeticos", "price": 4000, "desc": "Desbloqueia destaque especial de piloto"},
    {"id": "cosm_livery_carbon", "name": "Acabamento Fibra de Carbono", "category": "Cosmeticos", "price": 7500, "desc": "Visual exclusivo de garagem"},
]

SHOP_ITEMS_BY_ID: Dict[str, Dict[str, object]] = {
    str(item["id"]): item for item in SHOP_ITEMS
}

# Carros usados (desconto especial) e especiais/limitados vinculados ao catalogo real
USED_CAR_IDS: List[str] = [
    "toyota_sprinter_trueno",
    "honda_civic_type_r",
    "nissan_silvia_s15",
    "mazda_rx7_fd3s",
]

SPECIAL_CAR_IDS: List[str] = [
    "toyota_castrol_toms_supra",
    "nissan_pennzoil_nismo_gtr",
    "suzuki_escudo_pikes_peak",
    "polyphony_f094_s",
]

TOURNAMENT_POINTS_TABLE: Dict[int, int] = {1: 10, 2: 6, 3: 4, 4: 3, 5: 2, 6: 1}


def compute_division(skill_rating: int) -> str:
    sr = int(skill_rating)
    if sr >= 1600:
        return "Platina"
    if sr >= 1350:
        return "Ouro"
    if sr >= 1150:
        return "Prata"
    return "Bronze"

CAR_CATALOG: List[Dict[str, object]] = [
    {
        "id": "mazda_mx5_1800",
        "name": "Mazda MX-5 Miata 1.8i",
        "brand": "Mazda",
        "category": "Inicial",
        "drivetrain": "FR",
        "hp": 145,
        "price": 14000,
        "color": "#ef4444",
        "gt3_car_code": "0xe5bf95836856cae4",
    },
    {
        "id": "toyota_sprinter_trueno",
        "name": "Toyota Sprinter Trueno GT-APEX",
        "brand": "Toyota",
        "category": "Inicial",
        "drivetrain": "FR",
        "hp": 130,
        "price": 13500,
        "color": "#f8fafc",
    },
    {
        "id": "honda_civic_type_r",
        "name": "Honda Civic Type R (EK)",
        "brand": "Honda",
        "category": "Esportivo",
        "drivetrain": "FF",
        "hp": 185,
        "price": 19980,
        "color": "#fde047",
    },
    {
        "id": "nissan_silvia_s15",
        "name": "Nissan Silvia Spec-R Aero (S15)",
        "brand": "Nissan",
        "category": "Esportivo",
        "drivetrain": "FR",
        "hp": 250,
        "price": 25600,
        "color": "#38bdf8",
    },
    {
        "id": "subaru_impreza_wrx_sti",
        "name": "Subaru Impreza WRX STi Ver.VI",
        "brand": "Subaru",
        "category": "Rally / 4WD",
        "drivetrain": "4WD",
        "hp": 280,
        "price": 31980,
        "color": "#2563eb",
    },
    {
        "id": "mitsubishi_lancer_evo6",
        "name": "Mitsubishi Lancer Evolution VI GSR",
        "brand": "Mitsubishi",
        "category": "Rally / 4WD",
        "drivetrain": "4WD",
        "hp": 280,
        "price": 32480,
        "color": "#dc2626",
    },
    {
        "id": "mazda_rx7_fd3s",
        "name": "Mazda RX-7 Type RS (FD)",
        "brand": "Mazda",
        "category": "Esportivo",
        "drivetrain": "FR",
        "hp": 280,
        "price": 37780,
        "color": "#facc15",
    },
    {
        "id": "toyota_supra_rz",
        "name": "Toyota Supra RZ",
        "brand": "Toyota",
        "category": "GT",
        "drivetrain": "FR",
        "hp": 280,
        "price": 43900,
        "color": "#f97316",
    },
    {
        "id": "nissan_skyline_r34_gtr",
        "name": "Nissan Skyline GT-R V-spec II (R34)",
        "brand": "Nissan",
        "category": "GT",
        "drivetrain": "4WD",
        "hp": 280,
        "price": 57480,
        "color": "#1d4ed8",
    },
    {
        "id": "honda_nsx_type_s_zero",
        "name": "Honda NSX Type S Zero",
        "brand": "Honda",
        "category": "GT",
        "drivetrain": "MR",
        "hp": 280,
        "price": 98570,
        "color": "#fb923c",
    },
    {
        "id": "dodge_viper_gts",
        "name": "Dodge Viper GTS",
        "brand": "Dodge",
        "category": "Supercarro",
        "drivetrain": "FR",
        "hp": 450,
        "price": 78000,
        "color": "#1e40af",
    },
    {
        "id": "chevrolet_corvette_z06",
        "name": "Chevrolet Corvette Z06",
        "brand": "Chevrolet",
        "category": "Supercarro",
        "drivetrain": "FR",
        "hp": 385,
        "price": 54000,
        "color": "#b91c1c",
    },
    {
        "id": "toyota_castrol_toms_supra",
        "name": "Toyota Castrol TOM'S Supra JGTC",
        "brand": "Toyota",
        "category": "Corrida / JGTC",
        "drivetrain": "FR",
        "hp": 470,
        "price": 150000,
        "color": "#16a34a",
    },
    {
        "id": "nissan_pennzoil_nismo_gtr",
        "name": "Nissan PENNZOIL Nismo GT-R JGTC",
        "brand": "Nissan",
        "category": "Corrida / JGTC",
        "drivetrain": "FR",
        "hp": 495,
        "price": 165000,
        "color": "#eab308",
    },
    {
        "id": "suzuki_escudo_pikes_peak",
        "name": "Suzuki Escudo Pikes Peak Version",
        "brand": "Suzuki",
        "category": "Lendario",
        "drivetrain": "4WD",
        "hp": 981,
        "price": 350000,
        "color": "#dc2626",
    },
    {
        "id": "polyphony_f094_s",
        "name": "Polyphony Formula F094/S",
        "brand": "Polyphony Digital",
        "category": "Lendario",
        "drivetrain": "MR",
        "hp": 790,
        "price": 500000,
        "color": "#0ea5e9",
    },
]

CAR_CATALOG_BY_ID: Dict[str, Dict[str, object]] = {
    str(car["id"]): car for car in CAR_CATALOG
}


def load_rewards_table(config_path: Path = REWARDS_CONFIG_PATH) -> Dict[str, object]:
    """Carrega tabela de recompensas configuravel (ou padrao 10k/7k/5k/3k/1k)."""
    if config_path.exists():
        try:
            loaded = json.loads(config_path.read_text(encoding="utf-8"))
            if isinstance(loaded, dict) and isinstance(loaded.get("positions"), dict):
                return {
                    "positions": {str(k): int(v) for k, v in loaded["positions"].items()},
                    "default": int(loaded.get("default", DEFAULT_REWARDS_TABLE["default"])),
                }
        except (OSError, ValueError, TypeError):
            pass
    return {
        "positions": dict(DEFAULT_REWARDS_TABLE["positions"]),
        "default": int(DEFAULT_REWARDS_TABLE["default"]),
    }


def reward_for_position(position: int, rewards_table: Dict[str, object] | None = None) -> int:
    table = rewards_table or load_rewards_table()
    positions = table.get("positions", {})
    if isinstance(positions, dict) and str(position) in positions:
        return int(positions[str(position)])
    return int(table.get("default", 1000))


def xp_for_position(position: int) -> int:
    return int(DEFAULT_XP_TABLE.get(position, DEFAULT_XP_OTHER))


def compute_level(xp: int) -> int:
    return max(1, 1 + (max(0, int(xp)) // 500))
