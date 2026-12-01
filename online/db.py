"""Camada de persistencia SQLite do sistema online do Gran Turismo 3 Recompilado."""

from __future__ import annotations

import secrets
import sqlite3
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from .auth import (
    generate_recovery_code,
    generate_session_token,
    hash_secret,
    validate_registration,
    verify_secret,
)
from .config import (
    AVATARS,
    BASE_ILINK_UDP_PORT,
    CAR_CATALOG,
    CAR_CATALOG_BY_ID,
    DEFAULT_DB_PATH,
    GT3_TRACKS,
    ONLINE_TIMEOUT_SECONDS,
    SESSION_TTL_SECONDS,
    SHOP_ITEMS,
    SHOP_ITEMS_BY_ID,
    SPECIAL_CAR_IDS,
    STARTER_CAR_ID,
    STARTING_CREDITS,
    TOURNAMENT_POINTS_TABLE,
    USED_CAR_IDS,
    compute_division,
    compute_level,
    load_rewards_table,
    reward_for_position,
    xp_for_position,
)


class OnlineDatabase:
    """Gerencia todas as operacoes persistentes em SQLite com seguranca de threads."""

    def __init__(self, db_path: Path = DEFAULT_DB_PATH) -> None:
        self.db_path = Path(db_path)
        self.db_path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        self._conn = sqlite3.connect(str(self.db_path), check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        with self._lock:
            self._conn.execute("PRAGMA journal_mode=WAL;")
            self._conn.execute("PRAGMA foreign_keys=ON;")
            self._init_schema()

    def close(self) -> None:
        with self._lock:
            self._conn.close()

    def _init_schema(self) -> None:
        self._conn.executescript(
            """
            CREATE TABLE IF NOT EXISTS users (
                id TEXT PRIMARY KEY,
                username TEXT UNIQUE NOT NULL COLLATE NOCASE,
                driver_name TEXT NOT NULL,
                password_hash TEXT NOT NULL,
                recovery_code_hash TEXT NOT NULL,
                avatar TEXT NOT NULL DEFAULT 'helmet_red',
                credits INTEGER NOT NULL DEFAULT 18000,
                xp INTEGER NOT NULL DEFAULT 0,
                level INTEGER NOT NULL DEFAULT 1,
                wins INTEGER NOT NULL DEFAULT 0,
                races INTEGER NOT NULL DEFAULT 0,
                podiums INTEGER NOT NULL DEFAULT 0,
                equipped_car_id TEXT NOT NULL,
                created_at REAL NOT NULL,
                last_seen_at REAL NOT NULL
            );

            CREATE TABLE IF NOT EXISTS sessions (
                token TEXT PRIMARY KEY,
                user_id TEXT NOT NULL,
                client_ip TEXT NOT NULL DEFAULT '127.0.0.1',
                udp_port INTEGER NOT NULL DEFAULT 13940,
                created_at REAL NOT NULL,
                expires_at REAL NOT NULL,
                last_seen_at REAL NOT NULL,
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS friendships (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                requester_id TEXT NOT NULL,
                addressee_id TEXT NOT NULL,
                status TEXT NOT NULL CHECK(status IN ('pending', 'accepted', 'declined')),
                created_at REAL NOT NULL,
                updated_at REAL NOT NULL,
                UNIQUE(requester_id, addressee_id),
                FOREIGN KEY (requester_id) REFERENCES users(id) ON DELETE CASCADE,
                FOREIGN KEY (addressee_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS garage_cars (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                user_id TEXT NOT NULL,
                car_id TEXT NOT NULL,
                custom_color TEXT NOT NULL,
                acquired_at REAL NOT NULL,
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS rooms (
                id TEXT PRIMARY KEY,
                code TEXT UNIQUE NOT NULL,
                name TEXT NOT NULL,
                host_id TEXT NOT NULL,
                is_private INTEGER NOT NULL DEFAULT 0,
                track_name TEXT NOT NULL,
                laps INTEGER NOT NULL DEFAULT 3,
                max_players INTEGER NOT NULL DEFAULT 6,
                status TEXT NOT NULL DEFAULT 'waiting' CHECK(status IN ('waiting', 'racing', 'finished')),
                created_at REAL NOT NULL,
                FOREIGN KEY (host_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS room_members (
                room_id TEXT NOT NULL,
                user_id TEXT NOT NULL,
                ready INTEGER NOT NULL DEFAULT 0,
                udp_host TEXT NOT NULL DEFAULT '127.0.0.1',
                udp_port INTEGER NOT NULL DEFAULT 13940,
                car_id TEXT NOT NULL,
                joined_at REAL NOT NULL,
                PRIMARY KEY (room_id, user_id),
                FOREIGN KEY (room_id) REFERENCES rooms(id) ON DELETE CASCADE,
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS invites (
                id TEXT PRIMARY KEY,
                room_id TEXT NOT NULL,
                from_user_id TEXT NOT NULL,
                to_user_id TEXT NOT NULL,
                status TEXT NOT NULL DEFAULT 'pending' CHECK(status IN ('pending', 'accepted', 'declined', 'expired')),
                created_at REAL NOT NULL,
                FOREIGN KEY (room_id) REFERENCES rooms(id) ON DELETE CASCADE,
                FOREIGN KEY (from_user_id) REFERENCES users(id) ON DELETE CASCADE,
                FOREIGN KEY (to_user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS race_results (
                id TEXT PRIMARY KEY,
                match_id TEXT UNIQUE NOT NULL,
                room_id TEXT,
                track_name TEXT NOT NULL,
                finished_at REAL NOT NULL
            );

            CREATE TABLE IF NOT EXISTS race_result_entries (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                result_id TEXT NOT NULL,
                user_id TEXT NOT NULL,
                position INTEGER NOT NULL,
                car_id TEXT NOT NULL,
                credits_awarded INTEGER NOT NULL,
                xp_awarded INTEGER NOT NULL,
                FOREIGN KEY (result_id) REFERENCES race_results(id) ON DELETE CASCADE,
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS room_messages (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                room_id TEXT NOT NULL,
                user_id TEXT,
                sender_name TEXT NOT NULL,
                message TEXT NOT NULL,
                is_system INTEGER NOT NULL DEFAULT 0,
                created_at REAL NOT NULL,
                FOREIGN KEY (room_id) REFERENCES rooms(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS credit_transactions (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                user_id TEXT NOT NULL,
                tx_type TEXT NOT NULL,
                amount INTEGER NOT NULL,
                balance_after INTEGER NOT NULL,
                ref_id TEXT NOT NULL DEFAULT '',
                description TEXT NOT NULL DEFAULT '',
                created_at REAL NOT NULL,
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS user_inventory (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                user_id TEXT NOT NULL,
                item_id TEXT NOT NULL,
                category TEXT NOT NULL,
                acquired_at REAL NOT NULL,
                UNIQUE(user_id, item_id),
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS blocked_users (
                user_id TEXT NOT NULL,
                blocked_id TEXT NOT NULL,
                created_at REAL NOT NULL,
                PRIMARY KEY (user_id, blocked_id),
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE,
                FOREIGN KEY (blocked_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS private_messages (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                from_user_id TEXT NOT NULL,
                to_user_id TEXT NOT NULL,
                message TEXT NOT NULL,
                created_at REAL NOT NULL,
                FOREIGN KEY (from_user_id) REFERENCES users(id) ON DELETE CASCADE,
                FOREIGN KEY (to_user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS user_reports (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                reporter_id TEXT NOT NULL,
                target_id TEXT NOT NULL,
                reason TEXT NOT NULL,
                created_at REAL NOT NULL,
                FOREIGN KEY (reporter_id) REFERENCES users(id) ON DELETE CASCADE,
                FOREIGN KEY (target_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS user_achievements (
                user_id TEXT NOT NULL,
                code TEXT NOT NULL,
                title TEXT NOT NULL,
                unlocked_at REAL NOT NULL,
                PRIMARY KEY (user_id, code),
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS tournaments (
                id TEXT PRIMARY KEY,
                name TEXT NOT NULL,
                host_id TEXT,
                entry_fee INTEGER NOT NULL DEFAULT 2500,
                prize_pool INTEGER NOT NULL DEFAULT 25000,
                tracks_csv TEXT NOT NULL,
                max_players INTEGER NOT NULL DEFAULT 8,
                status TEXT NOT NULL DEFAULT 'open' CHECK(status IN ('open', 'active', 'finished')),
                current_round INTEGER NOT NULL DEFAULT 1,
                created_at REAL NOT NULL
            );

            CREATE TABLE IF NOT EXISTS tournament_entries (
                tournament_id TEXT NOT NULL,
                user_id TEXT NOT NULL,
                points INTEGER NOT NULL DEFAULT 0,
                joined_at REAL NOT NULL,
                PRIMARY KEY (tournament_id, user_id),
                FOREIGN KEY (tournament_id) REFERENCES tournaments(id) ON DELETE CASCADE,
                FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
            );
            """
        )
        self._migrate_schema_locked()
        self._seed_default_tournaments_locked()
        self._conn.commit()

    def _add_column_if_missing_locked(self, table: str, col: str, ddl: str) -> None:
        cols = {r["name"] for r in self._conn.execute(f"PRAGMA table_info({table})").fetchall()}
        if col not in cols:
            self._conn.execute(f"ALTER TABLE {table} ADD COLUMN {col} {ddl}")

    def _migrate_schema_locked(self) -> None:
        # Users competitive & profile columns
        self._add_column_if_missing_locked("users", "skill_rating", "INTEGER NOT NULL DEFAULT 1000")
        self._add_column_if_missing_locked("users", "season_points", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("users", "reputation", "INTEGER NOT NULL DEFAULT 100")
        self._add_column_if_missing_locked("users", "abandon_count", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("users", "play_time_seconds", "INTEGER NOT NULL DEFAULT 0")
        # Rooms advanced race & betting columns
        self._add_column_if_missing_locked("rooms", "password_hash", "TEXT NOT NULL DEFAULT ''")
        self._add_column_if_missing_locked("rooms", "allow_spectators", "INTEGER NOT NULL DEFAULT 1")
        self._add_column_if_missing_locked("rooms", "start_type", "TEXT NOT NULL DEFAULT 'standing'")
        self._add_column_if_missing_locked("rooms", "collisions", "INTEGER NOT NULL DEFAULT 1")
        self._add_column_if_missing_locked("rooms", "hp_limit", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("rooms", "category_filter", "TEXT NOT NULL DEFAULT 'Todas'")
        self._add_column_if_missing_locked("rooms", "penalty_mode", "TEXT NOT NULL DEFAULT 'light'")
        self._add_column_if_missing_locked("rooms", "prep_seconds", "INTEGER NOT NULL DEFAULT 30")
        self._add_column_if_missing_locked("rooms", "entry_fee", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("rooms", "prize_pool", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("rooms", "payout_p1", "INTEGER NOT NULL DEFAULT 60")
        self._add_column_if_missing_locked("rooms", "payout_p2", "INTEGER NOT NULL DEFAULT 25")
        self._add_column_if_missing_locked("rooms", "payout_p3", "INTEGER NOT NULL DEFAULT 15")
        self._add_column_if_missing_locked("rooms", "rematch_count", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("rooms", "bot_count", "INTEGER NOT NULL DEFAULT 0")
        # Room members spectator & bet reservation columns
        self._add_column_if_missing_locked("room_members", "is_spectator", "INTEGER NOT NULL DEFAULT 0")
        self._add_column_if_missing_locked("room_members", "entry_paid", "INTEGER NOT NULL DEFAULT 0")

    def _seed_default_tournaments_locked(self) -> None:
        cnt = self._conn.execute("SELECT COUNT(*) AS c FROM tournaments").fetchone()["c"]
        if int(cnt) > 0:
            return
        now = time.time()
        defaults = [
            ("tourn-gt3-cup-br", "Copa Gran Turismo 3 Brasil (3 Etapas)", 2000, 30000,
             "Mid-Field Raceway,Trial Mountain,Tokyo R246", 8),
            ("tourn-jgtc-masters", "Campeonato JGTC Masters (3 Etapas)", 5000, 60000,
             "Grand Valley Speedway,Laguna Seca Raceway,Special Stage Route 5", 8),
        ]
        for tid, name, fee, pool, tracks, max_p in defaults:
            self._conn.execute(
                """
                INSERT OR IGNORE INTO tournaments
                (id, name, host_id, entry_fee, prize_pool, tracks_csv, max_players, status, current_round, created_at)
                VALUES (?, ?, NULL, ?, ?, ?, ?, 'open', 1, ?)
                """,
                (tid, name, fee, pool, tracks, max_p, now),
            )

    def _record_tx_locked(
        self, user_id: str, tx_type: str, amount: int, balance_after: int, ref_id: str = "", description: str = ""
    ) -> None:
        self._conn.execute(
            """
            INSERT INTO credit_transactions (user_id, tx_type, amount, balance_after, ref_id, description, created_at)
            VALUES (?, ?, ?, ?, ?, ?, ?)
            """,
            (user_id, tx_type, int(amount), int(balance_after), ref_id, description, time.time()),
        )

    def _unlock_achievement_locked(self, user_id: str, code: str, title: str) -> None:
        self._conn.execute(
            "INSERT OR IGNORE INTO user_achievements (user_id, code, title, unlocked_at) VALUES (?, ?, ?, ?)",
            (user_id, code, title, time.time()),
        )

    # ------------------------------------------------------------------
    # Helpers internos
    # ------------------------------------------------------------------

    @staticmethod
    def _avatar_meta(avatar_id: str) -> Dict[str, str]:
        for av in AVATARS:
            if av["id"] == avatar_id:
                return av
        return AVATARS[0]

    @staticmethod
    def _car_meta(car_id: str) -> Dict[str, Any]:
        return dict(CAR_CATALOG_BY_ID.get(car_id, CAR_CATALOG_BY_ID[STARTER_CAR_ID]))

    def _is_user_online_locked(self, user_id: str, now: float) -> bool:
        row = self._conn.execute(
            "SELECT MAX(last_seen_at) AS seen FROM sessions WHERE user_id = ? AND expires_at > ?",
            (user_id, now),
        ).fetchone()
        if not row or row["seen"] is None:
            return False
        return (now - float(row["seen"])) <= ONLINE_TIMEOUT_SECONDS

    def _format_user_public_locked(self, row: sqlite3.Row, now: float) -> Dict[str, Any]:
        car = self._car_meta(row["equipped_car_id"])
        avatar = self._avatar_meta(row["avatar"])
        online = self._is_user_online_locked(row["id"], now)
        wins = int(row["wins"])
        races = int(row["races"])
        skill_rating = int(row["skill_rating"]) if "skill_rating" in row.keys() else 1000
        season_points = int(row["season_points"]) if "season_points" in row.keys() else 0
        reputation = int(row["reputation"]) if "reputation" in row.keys() else 100
        play_time = int(row["play_time_seconds"]) if "play_time_seconds" in row.keys() else 0
        return {
            "id": row["id"],
            "username": row["username"],
            "driver_name": row["driver_name"],
            "avatar": row["avatar"],
            "avatar_icon": avatar["icon"],
            "avatar_color": avatar["color"],
            "online": online,
            "credits": int(row["credits"]),
            "xp": int(row["xp"]),
            "level": int(row["level"]),
            "wins": wins,
            "races": races,
            "losses": max(0, races - wins),
            "podiums": int(row["podiums"]),
            "win_rate": round((wins / races) * 100.0, 1) if races > 0 else 0.0,
            "skill_rating": skill_rating,
            "season_points": season_points,
            "division": compute_division(skill_rating),
            "reputation": reputation,
            "play_time_seconds": play_time,
            "equipped_car_id": row["equipped_car_id"],
            "equipped_car_name": car["name"],
            "equipped_car_hp": car["hp"],
            "equipped_car_category": car["category"],
            "created_at": float(row["created_at"]),
            "last_seen_at": float(row["last_seen_at"]),
        }

    # ------------------------------------------------------------------
    # 3. Sistema de Contas e Cadastro
    # ------------------------------------------------------------------

    def register_user(
        self,
        username: str,
        driver_name: str,
        password: str,
        avatar: str = "helmet_red",
        client_ip: str = "127.0.0.1",
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        ok, err = validate_registration(username, driver_name, password)
        if not ok:
            return None, err

        clean_user = username.strip()
        clean_driver = driver_name.strip()
        avatar_id = avatar if any(a["id"] == avatar for a in AVATARS) else AVATARS[0]["id"]
        user_id = str(uuid.uuid4())
        recovery_code = generate_recovery_code()
        now = time.time()
        starter = CAR_CATALOG_BY_ID[STARTER_CAR_ID]

        with self._lock:
            exists = self._conn.execute(
                "SELECT id FROM users WHERE username = ?", (clean_user,)
            ).fetchone()
            if exists:
                return None, "Este nome de usuario ja esta em uso."

            self._conn.execute(
                """
                INSERT INTO users (
                    id, username, driver_name, password_hash, recovery_code_hash,
                    avatar, credits, xp, level, wins, races, podiums,
                    equipped_car_id, created_at, last_seen_at
                ) VALUES (?, ?, ?, ?, ?, ?, ?, 0, 1, 0, 0, 0, ?, ?, ?)
                """,
                (
                    user_id,
                    clean_user,
                    clean_driver,
                    hash_secret(password),
                    hash_secret(recovery_code),
                    avatar_id,
                    STARTING_CREDITS,
                    STARTER_CAR_ID,
                    now,
                    now,
                ),
            )
            self._conn.execute(
                "INSERT INTO garage_cars (user_id, car_id, custom_color, acquired_at) VALUES (?, ?, ?, ?)",
                (user_id, STARTER_CAR_ID, str(starter["color"]), now),
            )

            token = generate_session_token()
            self._conn.execute(
                """
                INSERT INTO sessions (token, user_id, client_ip, udp_port, created_at, expires_at, last_seen_at)
                VALUES (?, ?, ?, ?, ?, ?, ?)
                """,
                (token, user_id, client_ip, BASE_ILINK_UDP_PORT, now, now + SESSION_TTL_SECONDS, now),
            )
            self._conn.commit()

            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            return {
                "token": token,
                "recovery_code": recovery_code,
                "user": self._format_user_public_locked(row, now),
            }, None

    def create_guest_user(
        self, client_ip: str = "127.0.0.1"
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        """Cria uma conta de visitante instantanea para testar o Hub Online em 1 clique."""
        suffix = secrets.token_hex(2).upper()
        username = f"visitante_{suffix.lower()}"
        driver_name = f"Piloto {suffix}"
        avatar = AVATARS[secrets.randbelow(len(AVATARS))]["id"]
        password = secrets.token_hex(12)
        res, err = self.register_user(
            username=username,
            driver_name=driver_name,
            password=password,
            avatar=avatar,
            client_ip=client_ip,
        )
        if err or not res:
            return None, err or "Falha ao criar sessao de visitante."
        res["is_guest"] = True
        return res, None

    def login_user(
        self,
        username: str,
        password: str,
        client_ip: str = "127.0.0.1",
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        clean_user = (username or "").strip()
        if not clean_user or not password:
            return None, "Informe usuario e senha."

        now = time.time()
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM users WHERE username = ?", (clean_user,)
            ).fetchone()
            if not row or not verify_secret(password, row["password_hash"]):
                return None, "Usuario ou senha invalidos."

            token = generate_session_token()
            self._conn.execute(
                """
                INSERT INTO sessions (token, user_id, client_ip, udp_port, created_at, expires_at, last_seen_at)
                VALUES (?, ?, ?, ?, ?, ?, ?)
                """,
                (token, row["id"], client_ip, BASE_ILINK_UDP_PORT, now, now + SESSION_TTL_SECONDS, now),
            )
            self._conn.execute("UPDATE users SET last_seen_at = ? WHERE id = ?", (now, row["id"]))
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM users WHERE id = ?", (row["id"],)).fetchone()
            return {
                "token": token,
                "user": self._format_user_public_locked(updated, now),
            }, None

    def logout_session(self, token: str) -> bool:
        with self._lock:
            cur = self._conn.execute("DELETE FROM sessions WHERE token = ?", (token,))
            self._conn.commit()
            return cur.rowcount > 0

    def recover_password(
        self, username: str, recovery_code: str, new_password: str
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        clean_user = (username or "").strip()
        clean_code = (recovery_code or "").strip().upper()
        if not new_password or len(new_password) < 6:
            return None, "A nova senha deve ter pelo menos 6 caracteres."

        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM users WHERE username = ?", (clean_user,)
            ).fetchone()
            if not row or not verify_secret(clean_code, row["recovery_code_hash"]):
                return None, "Usuario ou codigo de recuperacao invalido."

            new_recovery = generate_recovery_code()
            self._conn.execute(
                "UPDATE users SET password_hash = ?, recovery_code_hash = ? WHERE id = ?",
                (hash_secret(new_password), hash_secret(new_recovery), row["id"]),
            )
            self._conn.execute("DELETE FROM sessions WHERE user_id = ?", (row["id"],))
            self._conn.commit()
            return {
                "recovered": True,
                "new_recovery_code": new_recovery,
            }, None

    def get_session_user(
        self, token: str, client_ip: Optional[str] = None
    ) -> Optional[Dict[str, Any]]:
        if not token:
            return None
        now = time.time()
        with self._lock:
            sess = self._conn.execute(
                "SELECT * FROM sessions WHERE token = ? AND expires_at > ?", (token, now)
            ).fetchone()
            if not sess:
                return None
            if client_ip:
                self._conn.execute(
                    "UPDATE sessions SET last_seen_at = ?, client_ip = ? WHERE token = ?",
                    (now, client_ip, token),
                )
            else:
                self._conn.execute(
                    "UPDATE sessions SET last_seen_at = ? WHERE token = ?", (now, token)
                )
            self._conn.execute("UPDATE users SET last_seen_at = ? WHERE id = ?", (now, sess["user_id"]))
            self._conn.commit()
            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (sess["user_id"],)).fetchone()
            if not row:
                return None
            return self._format_user_public_locked(row, now)

    def get_user_by_id(self, user_id: str) -> Optional[Dict[str, Any]]:
        if not user_id:
            return None
        now = time.time()
        with self._lock:
            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            if not row:
                return None
            return self._format_user_public_locked(row, now)

    def update_profile(
        self, user_id: str, driver_name: Optional[str] = None, avatar: Optional[str] = None
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            if not row:
                return None, "Conta nao encontrada."
            new_driver = row["driver_name"]
            new_avatar = row["avatar"]
            if driver_name is not None:
                clean = driver_name.strip()
                if len(clean) < 2 or len(clean) > 28:
                    return None, "Nome de piloto deve ter entre 2 e 28 caracteres."
                new_driver = clean
            if avatar is not None and any(a["id"] == avatar for a in AVATARS):
                new_avatar = avatar
            self._conn.execute(
                "UPDATE users SET driver_name = ?, avatar = ? WHERE id = ?",
                (new_driver, new_avatar, user_id),
            )
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            return self._format_user_public_locked(updated, now), None

    # ------------------------------------------------------------------
    # 4. Jogadores Online & Perfis
    # ------------------------------------------------------------------

    def list_players(self, only_online: bool = False) -> List[Dict[str, Any]]:
        now = time.time()
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM users ORDER BY last_seen_at DESC, wins DESC"
            ).fetchall()
            players = [self._format_user_public_locked(r, now) for r in rows]
            if only_online:
                players = [p for p in players if p["online"]]
            players.sort(key=lambda p: (not p["online"], -p["wins"], -p["level"], p["driver_name"].lower()))
            return players

    def get_public_profile(self, user_id: str) -> Optional[Dict[str, Any]]:
        now = time.time()
        with self._lock:
            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            if not row:
                return None
            profile = self._format_user_public_locked(row, now)
            garage_rows = self._conn.execute(
                "SELECT car_id, custom_color, acquired_at FROM garage_cars WHERE user_id = ? ORDER BY acquired_at DESC",
                (user_id,),
            ).fetchall()
            profile["garage_count"] = len(garage_rows)
            profile["garage_preview"] = [
                {
                    "car_id": g["car_id"],
                    "name": self._car_meta(g["car_id"])["name"],
                    "hp": self._car_meta(g["car_id"])["hp"],
                    "custom_color": g["custom_color"],
                }
                for g in garage_rows[:8]
            ]
            history_rows = self._conn.execute(
                """
                SELECT r.track_name, r.finished_at, e.position, e.car_id, e.credits_awarded, e.xp_awarded
                FROM race_result_entries e
                JOIN race_results r ON r.id = e.result_id
                WHERE e.user_id = ?
                ORDER BY r.finished_at DESC
                LIMIT 10
                """,
                (user_id,),
            ).fetchall()
            profile["recent_races"] = [
                {
                    "track_name": h["track_name"],
                    "finished_at": float(h["finished_at"]),
                    "position": int(h["position"]),
                    "car_name": self._car_meta(h["car_id"])["name"],
                    "credits_awarded": int(h["credits_awarded"]),
                    "xp_awarded": int(h["xp_awarded"]),
                }
                for h in history_rows
            ]
            return profile

    # ------------------------------------------------------------------
    # 5. Sistema de Amigos
    # ------------------------------------------------------------------

    def send_friend_request(self, requester_id: str, target_user_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        if requester_id == target_user_id:
            return None, "Voce nao pode adicionar a si mesmo."
        now = time.time()
        with self._lock:
            target = self._conn.execute("SELECT id FROM users WHERE id = ?", (target_user_id,)).fetchone()
            if not target:
                return None, "Jogador nao encontrado."

            existing = self._conn.execute(
                """
                SELECT * FROM friendships
                WHERE (requester_id = ? AND addressee_id = ?)
                   OR (requester_id = ? AND addressee_id = ?)
                """,
                (requester_id, target_user_id, target_user_id, requester_id),
            ).fetchone()
            if existing:
                if existing["status"] == "accepted":
                    return None, "Voces ja sao amigos."
                if existing["status"] == "pending":
                    if existing["requester_id"] == target_user_id:
                        self._conn.execute(
                            "UPDATE friendships SET status = 'accepted', updated_at = ? WHERE id = ?",
                            (now, existing["id"]),
                        )
                        self._conn.commit()
                        return {"status": "accepted", "auto_accepted": True}, None
                    return None, "Solicitacao de amizade ja enviada."
                self._conn.execute(
                    "UPDATE friendships SET requester_id = ?, addressee_id = ?, status = 'pending', updated_at = ? WHERE id = ?",
                    (requester_id, target_user_id, now, existing["id"]),
                )
                self._conn.commit()
                return {"status": "pending", "friendship_id": int(existing["id"])}, None

            cur = self._conn.execute(
                """
                INSERT INTO friendships (requester_id, addressee_id, status, created_at, updated_at)
                VALUES (?, ?, 'pending', ?, ?)
                """,
                (requester_id, target_user_id, now, now),
            )
            self._conn.commit()
            return {"status": "pending", "friendship_id": int(cur.lastrowid)}, None

    def respond_friend_request(
        self, user_id: str, requester_id: str, accept: bool
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            row = self._conn.execute(
                """
                SELECT * FROM friendships
                WHERE requester_id = ? AND addressee_id = ? AND status = 'pending'
                """,
                (requester_id, user_id),
            ).fetchone()
            if not row:
                return None, "Solicitacao de amizade pendente nao encontrada."
            new_status = "accepted" if accept else "declined"
            self._conn.execute(
                "UPDATE friendships SET status = ?, updated_at = ? WHERE id = ?",
                (new_status, now, row["id"]),
            )
            self._conn.commit()
            return {"status": new_status, "requester_id": requester_id}, None

    def remove_friend(self, user_id: str, other_user_id: str) -> bool:
        with self._lock:
            cur = self._conn.execute(
                """
                DELETE FROM friendships
                WHERE (requester_id = ? AND addressee_id = ?)
                   OR (requester_id = ? AND addressee_id = ?)
                """,
                (user_id, other_user_id, other_user_id, user_id),
            )
            self._conn.commit()
            return cur.rowcount > 0

    def list_friends(self, user_id: str) -> Dict[str, List[Dict[str, Any]]]:
        now = time.time()
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT * FROM friendships
                WHERE requester_id = ? OR addressee_id = ?
                ORDER BY updated_at DESC
                """,
                (user_id, user_id),
            ).fetchall()

            friends: List[Dict[str, Any]] = []
            incoming: List[Dict[str, Any]] = []
            outgoing: List[Dict[str, Any]] = []

            for r in rows:
                other_id = r["addressee_id"] if r["requester_id"] == user_id else r["requester_id"]
                u_row = self._conn.execute("SELECT * FROM users WHERE id = ?", (other_id,)).fetchone()
                if not u_row:
                    continue
                player = self._format_user_public_locked(u_row, now)
                if r["status"] == "accepted":
                    friends.append(player)
                elif r["status"] == "pending":
                    if r["addressee_id"] == user_id:
                        incoming.append(player)
                    else:
                        outgoing.append(player)

            friends.sort(key=lambda p: (not p["online"], p["driver_name"].lower()))
            return {
                "friends": friends,
                "incoming_requests": incoming,
                "outgoing_requests": outgoing,
            }

    # ------------------------------------------------------------------
    # 6. Salas e Convites para Corridas
    # ------------------------------------------------------------------

    def _next_room_udp_port_locked(self, room_id: str) -> int:
        used = {
            int(r["udp_port"])
            for r in self._conn.execute(
                "SELECT udp_port FROM room_members WHERE room_id = ?", (room_id,)
            ).fetchall()
        }
        port = BASE_ILINK_UDP_PORT
        while port in used:
            port += 1
        return port

    def _format_room_locked(self, room_row: sqlite3.Row, now: float) -> Dict[str, Any]:
        members_rows = self._conn.execute(
            """
            SELECT rm.*, u.username, u.driver_name, u.avatar, u.level, u.wins, u.equipped_car_id
            FROM room_members rm
            JOIN users u ON u.id = rm.user_id
            WHERE rm.room_id = ?
            ORDER BY rm.joined_at ASC
            """,
            (room_row["id"],),
        ).fetchall()

        members = []
        for m in members_rows:
            av = self._avatar_meta(m["avatar"])
            car = self._car_meta(m["equipped_car_id"])
            members.append(
                {
                    "user_id": m["user_id"],
                    "username": m["username"],
                    "driver_name": m["driver_name"],
                    "avatar": m["avatar"],
                    "avatar_icon": av["icon"],
                    "avatar_color": av["color"],
                    "level": int(m["level"]),
                    "wins": int(m["wins"]),
                    "is_host": m["user_id"] == room_row["host_id"],
                    "ready": bool(m["ready"]),
                    "is_spectator": bool(m["is_spectator"]) if "is_spectator" in m.keys() else False,
                    "entry_paid": int(m["entry_paid"]) if "entry_paid" in m.keys() else 0,
                    "udp_host": m["udp_host"],
                    "udp_port": int(m["udp_port"]),
                    "car_id": m["equipped_car_id"],
                    "car_name": car["name"],
                    "car_hp": int(car["hp"]),
                    "online": self._is_user_online_locked(m["user_id"], now),
                }
            )

        rkeys = room_row.keys()
        return {
            "id": room_row["id"],
            "code": room_row["code"],
            "name": room_row["name"],
            "host_id": room_row["host_id"],
            "is_private": bool(room_row["is_private"]),
            "has_password": bool(room_row["password_hash"]) if "password_hash" in rkeys else False,
            "allow_spectators": bool(room_row["allow_spectators"]) if "allow_spectators" in rkeys else True,
            "track_name": room_row["track_name"],
            "laps": int(room_row["laps"]),
            "max_players": int(room_row["max_players"]),
            "start_type": room_row["start_type"] if "start_type" in rkeys else "standing",
            "collisions": bool(room_row["collisions"]) if "collisions" in rkeys else True,
            "hp_limit": int(room_row["hp_limit"]) if "hp_limit" in rkeys else 0,
            "category_filter": room_row["category_filter"] if "category_filter" in rkeys else "Todas",
            "penalty_mode": room_row["penalty_mode"] if "penalty_mode" in rkeys else "light",
            "prep_seconds": int(room_row["prep_seconds"]) if "prep_seconds" in rkeys else 30,
            "entry_fee": int(room_row["entry_fee"]) if "entry_fee" in rkeys else 0,
            "prize_pool": int(room_row["prize_pool"]) if "prize_pool" in rkeys else 0,
            "payout_p1": int(room_row["payout_p1"]) if "payout_p1" in rkeys else 60,
            "payout_p2": int(room_row["payout_p2"]) if "payout_p2" in rkeys else 25,
            "payout_p3": int(room_row["payout_p3"]) if "payout_p3" in rkeys else 15,
            "rematch_count": int(room_row["rematch_count"]) if "rematch_count" in rkeys else 0,
            "status": room_row["status"],
            "created_at": float(room_row["created_at"]),
            "members": members,
            "member_count": len(members),
        }

    def create_room(
        self,
        host_id: str,
        name: str,
        track_name: str = GT3_TRACKS[0],
        laps: int = 3,
        max_players: int = 6,
        is_private: bool = False,
        udp_host: str = "127.0.0.1",
        password: str = "",
        allow_spectators: bool = True,
        start_type: str = "standing",
        collisions: bool = True,
        hp_limit: int = 0,
        category_filter: str = "Todas",
        penalty_mode: str = "light",
        prep_seconds: int = 30,
        entry_fee: int = 0,
        payout_p1: int = 60,
        payout_p2: int = 25,
        payout_p3: int = 15,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        clean_name = (name or "Sala GT3 Online").strip()[:40] or "Sala GT3 Online"
        clean_track = track_name if track_name in GT3_TRACKS else GT3_TRACKS[0]
        clean_laps = max(1, min(99, int(laps)))
        clean_max = max(2, min(8, int(max_players)))
        clean_start = start_type if start_type in ("standing", "rolling") else "standing"
        clean_penalty = penalty_mode if penalty_mode in ("none", "light", "strict") else "light"
        clean_hp = max(0, min(1500, int(hp_limit)))
        clean_prep = max(10, min(180, int(prep_seconds)))
        clean_fee = max(0, min(100000, int(entry_fee)))
        p1, p2, p3 = int(payout_p1), int(payout_p2), int(payout_p3)
        if p1 < 0 or p2 < 0 or p3 < 0 or (p1 + p2 + p3) != 100:
            p1, p2, p3 = 60, 25, 15
        pw_hash = hash_secret(password.strip()) if (password or "").strip() else ""

        with self._lock:
            user = self._conn.execute("SELECT * FROM users WHERE id = ?", (host_id,)).fetchone()
            if not user:
                return None, "Usuario nao encontrado."
            if clean_fee > 0 and int(user["credits"]) < clean_fee:
                return None, f"Saldo insuficiente para apostar Cr. {clean_fee}."
            car_meta = self._car_meta(user["equipped_car_id"])
            if clean_hp > 0 and int(car_meta["hp"]) > clean_hp:
                return None, f"Seu carro ({car_meta['hp']} HP) excede o limite da sala ({clean_hp} HP)."

            # Remove host de outras salas anteriores antes de criar nova (reembolsando apostas previas)
            self._remove_user_from_all_rooms_locked(host_id)
            user = self._conn.execute("SELECT * FROM users WHERE id = ?", (host_id,)).fetchone()

            room_id = str(uuid.uuid4())
            code = secrets.token_hex(3).upper()
            initial_pool = 0
            host_paid = 0
            if clean_fee > 0:
                new_bal = int(user["credits"]) - clean_fee
                self._conn.execute("UPDATE users SET credits = ? WHERE id = ?", (new_bal, host_id))
                self._record_tx_locked(host_id, "bet_reserve", -clean_fee, new_bal, room_id, f"Aposta sala {code}")
                initial_pool = clean_fee
                host_paid = clean_fee

            self._conn.execute(
                """
                INSERT INTO rooms (
                    id, code, name, host_id, is_private, track_name, laps, max_players, status, created_at,
                    password_hash, allow_spectators, start_type, collisions, hp_limit, category_filter,
                    penalty_mode, prep_seconds, entry_fee, prize_pool, payout_p1, payout_p2, payout_p3, rematch_count
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'waiting', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0)
                """,
                (
                    room_id, code, clean_name, host_id, 1 if is_private else 0, clean_track, clean_laps,
                    clean_max, now, pw_hash, 1 if allow_spectators else 0, clean_start,
                    1 if collisions else 0, clean_hp, (category_filter or "Todas")[:24],
                    clean_penalty, clean_prep, clean_fee, initial_pool, p1, p2, p3,
                ),
            )
            self._conn.execute(
                """
                INSERT INTO room_members (room_id, user_id, ready, udp_host, udp_port, car_id, joined_at, is_spectator, entry_paid)
                VALUES (?, ?, 1, ?, ?, ?, ?, 0, ?)
                """,
                (room_id, host_id, udp_host or "127.0.0.1", BASE_ILINK_UDP_PORT, user["equipped_car_id"], now, host_paid),
            )
            self._conn.commit()
            room_row = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            return self._format_room_locked(room_row, now), None

    def _refund_member_bet_locked(self, room_id: str, user_id: str, reason: str = "Reembolso aposta") -> int:
        mem = self._conn.execute(
            "SELECT entry_paid FROM room_members WHERE room_id = ? AND user_id = ?", (room_id, user_id)
        ).fetchone()
        if not mem or int(mem["entry_paid"]) <= 0:
            return 0
        paid = int(mem["entry_paid"])
        u = self._conn.execute("SELECT credits FROM users WHERE id = ?", (user_id,)).fetchone()
        if u:
            new_bal = int(u["credits"]) + paid
            self._conn.execute("UPDATE users SET credits = ? WHERE id = ?", (new_bal, user_id))
            self._record_tx_locked(user_id, "bet_refund", paid, new_bal, room_id, reason)
        self._conn.execute(
            "UPDATE room_members SET entry_paid = 0 WHERE room_id = ? AND user_id = ?", (room_id, user_id)
        )
        self._conn.execute(
            "UPDATE rooms SET prize_pool = MAX(0, prize_pool - ?) WHERE id = ?", (paid, room_id)
        )
        return paid

    def _remove_user_from_all_rooms_locked(self, user_id: str) -> None:
        memberships = self._conn.execute(
            "SELECT room_id FROM room_members WHERE user_id = ?", (user_id,)
        ).fetchall()
        for m in memberships:
            self._leave_room_locked(m["room_id"], user_id)

    def _leave_room_locked(self, room_id: str, user_id: str) -> None:
        room_row = self._conn.execute("SELECT host_id, status FROM rooms WHERE id = ?", (room_id,)).fetchone()
        if room_row and room_row["status"] == "waiting":
            self._refund_member_bet_locked(room_id, user_id, "Saida da sala antes da largada")
        elif room_row and room_row["status"] == "racing":
            # Penaliza abandono em corrida ativa
            self._conn.execute(
                "UPDATE users SET abandon_count = abandon_count + 1, reputation = MAX(0, reputation - 10) WHERE id = ?",
                (user_id,),
            )
        self._conn.execute(
            "DELETE FROM room_members WHERE room_id = ? AND user_id = ?", (room_id, user_id)
        )
        remaining = self._conn.execute(
            "SELECT user_id FROM room_members WHERE room_id = ? ORDER BY joined_at ASC",
            (room_id,),
        ).fetchall()
        if not remaining:
            self._conn.execute("DELETE FROM rooms WHERE id = ?", (room_id,))
        else:
            if room_row and room_row["host_id"] == user_id:
                self._conn.execute(
                    "UPDATE rooms SET host_id = ? WHERE id = ?", (remaining[0]["user_id"], room_id)
                )

    def list_rooms(self, viewer_id: str) -> List[Dict[str, Any]]:
        now = time.time()
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT DISTINCT r.*
                FROM rooms r
                LEFT JOIN room_members rm ON rm.room_id = r.id
                WHERE r.is_private = 0 OR r.host_id = ? OR rm.user_id = ?
                ORDER BY r.created_at DESC
                """,
                (viewer_id, viewer_id),
            ).fetchall()
            return [self._format_room_locked(r, now) for r in rows]

    def get_room(self, room_id: str) -> Optional[Dict[str, Any]]:
        now = time.time()
        with self._lock:
            row = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not row:
                return None
            return self._format_room_locked(row, now)

    def join_room(
        self,
        room_id: str,
        user_id: str,
        udp_host: str = "127.0.0.1",
        allow_private: bool = False,
        password: str = "",
        as_spectator: bool = False,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            already = self._conn.execute(
                "SELECT 1 FROM room_members WHERE room_id = ? AND user_id = ?", (room_id, user_id)
            ).fetchone()
            if already:
                return self._format_room_locked(room, now), None
            if room["is_private"] and not allow_private:
                has_invite = self._conn.execute(
                    "SELECT 1 FROM invites WHERE room_id = ? AND to_user_id = ? AND status IN ('pending', 'accepted')",
                    (room_id, user_id),
                ).fetchone()
                if not has_invite:
                    return None, "Sala privada: necessario convite ou codigo da sala."
            pw_hash = room["password_hash"] if "password_hash" in room.keys() else ""
            if pw_hash and not allow_private:
                if not password or not verify_secret(password.strip(), pw_hash):
                    return None, "Senha da sala incorreta."
            if as_spectator and not bool(room["allow_spectators"]):
                return None, "Esta sala nao permite espectadores."
            if not as_spectator:
                count = self._conn.execute(
                    "SELECT COUNT(*) AS c FROM room_members WHERE room_id = ? AND is_spectator = 0", (room_id,)
                ).fetchone()["c"]
                if int(count) >= int(room["max_players"]):
                    return None, "Sala cheia."
            user = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            if not user:
                return None, "Usuario nao encontrado."
            hp_limit = int(room["hp_limit"]) if "hp_limit" in room.keys() else 0
            if not as_spectator and hp_limit > 0:
                car_meta = self._car_meta(user["equipped_car_id"])
                if int(car_meta["hp"]) > hp_limit:
                    return None, f"Seu carro ({car_meta['hp']} HP) excede o limite ({hp_limit} HP)."

            self._remove_user_from_all_rooms_locked(user_id)
            udp_port = self._next_room_udp_port_locked(room_id)
            self._conn.execute(
                """
                INSERT INTO room_members (room_id, user_id, ready, udp_host, udp_port, car_id, joined_at, is_spectator, entry_paid)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, 0)
                """,
                (room_id, user_id, 1 if as_spectator else 0, udp_host or "127.0.0.1", udp_port, user["equipped_car_id"], now, 1 if as_spectator else 0),
            )
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            return self._format_room_locked(updated, now), None

    def join_room_by_code(
        self, code: str, user_id: str, udp_host: str = "127.0.0.1"
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        clean_code = (code or "").strip().upper()
        with self._lock:
            room = self._conn.execute("SELECT id FROM rooms WHERE code = ?", (clean_code,)).fetchone()
            if not room:
                return None, "Codigo de sala invalido."
            return self.join_room(room["id"], user_id, udp_host=udp_host, allow_private=True)

    def leave_room(self, room_id: str, user_id: str) -> bool:
        with self._lock:
            self._leave_room_locked(room_id, user_id)
            self._conn.commit()
            return True

    def set_room_ready(
        self, room_id: str, user_id: str, ready: bool, udp_host: Optional[str] = None, udp_port: Optional[int] = None
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            member = self._conn.execute(
                "SELECT * FROM room_members WHERE room_id = ? AND user_id = ?", (room_id, user_id)
            ).fetchone()
            if not member:
                return None, "Voce nao esta nesta sala."
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            entry_fee = int(room["entry_fee"]) if "entry_fee" in room.keys() else 0
            is_spec = bool(member["is_spectator"]) if "is_spectator" in member.keys() else False
            already_paid = int(member["entry_paid"]) if "entry_paid" in member.keys() else 0

            # Reserva ou reembolsa aposta server-side com protecao contra duplicacao
            if entry_fee > 0 and not is_spec and room["status"] == "waiting":
                if ready and already_paid == 0:
                    u = self._conn.execute("SELECT credits FROM users WHERE id = ?", (user_id,)).fetchone()
                    if not u or int(u["credits"]) < entry_fee:
                        return None, f"Creditos insuficientes para apostar Cr. {entry_fee}."
                    new_bal = int(u["credits"]) - entry_fee
                    self._conn.execute("UPDATE users SET credits = ? WHERE id = ?", (new_bal, user_id))
                    self._record_tx_locked(user_id, "bet_reserve", -entry_fee, new_bal, room_id, f"Aposta sala {room['code']}")
                    self._conn.execute(
                        "UPDATE room_members SET entry_paid = ? WHERE room_id = ? AND user_id = ?",
                        (entry_fee, room_id, user_id),
                    )
                    self._conn.execute(
                        "UPDATE rooms SET prize_pool = prize_pool + ? WHERE id = ?",
                        (entry_fee, room_id),
                    )
                elif not ready and already_paid > 0:
                    self._refund_member_bet_locked(room_id, user_id, "Cancelou confirmacao de aposta")

            new_host = udp_host.strip() if udp_host else member["udp_host"]
            new_port = int(udp_port) if udp_port and 1024 <= int(udp_port) <= 65535 else int(member["udp_port"])
            self._conn.execute(
                "UPDATE room_members SET ready = ?, udp_host = ?, udp_port = ? WHERE room_id = ? AND user_id = ?",
                (1 if ready else 0, new_host, new_port, room_id, user_id),
            )
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            return self._format_room_locked(updated, now), None

    def update_room_settings(
        self,
        room_id: str,
        host_id: str,
        track_name: Optional[str] = None,
        laps: Optional[int] = None,
        is_private: Optional[bool] = None,
        name: Optional[str] = None,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            if room["host_id"] != host_id:
                return None, "Apenas o anfitriao pode configurar a sala."
            new_track = track_name if (track_name in GT3_TRACKS) else room["track_name"]
            new_laps = max(1, min(99, int(laps))) if laps is not None else int(room["laps"])
            new_priv = (1 if is_private else 0) if is_private is not None else int(room["is_private"])
            new_name = (name.strip()[:40] or room["name"]) if name is not None else room["name"]
            self._conn.execute(
                "UPDATE rooms SET track_name = ?, laps = ?, is_private = ?, name = ? WHERE id = ?",
                (new_track, new_laps, new_priv, new_name, room_id),
            )
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            return self._format_room_locked(updated, now), None

    def start_room_race(self, room_id: str, host_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            if room["host_id"] != host_id:
                return None, "Apenas o anfitriao pode iniciar a corrida."
            members = self._conn.execute(
                "SELECT * FROM room_members WHERE room_id = ?", (room_id,)
            ).fetchall()
            if not members:
                return None, "Sala sem participantes."
            not_ready = [m["user_id"] for m in members if not m["ready"] and m["user_id"] != host_id]
            if not_ready:
                return None, "Todos os participantes precisam marcar 'Pronto' antes de iniciar."
            self._conn.execute("UPDATE rooms SET status = 'racing', bot_count = 0 WHERE id = ?", (room_id,))
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            return self._format_room_locked(updated, now), None

    def start_bot_race(
        self, room_id: str, host_id: str, bot_count: int = 5
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        """Permite ao anfitriao iniciar uma corrida solo (ou com amigos) contra bots IA do GT3."""
        now = time.time()
        clean_bots = max(1, min(5, int(bot_count or 5)))
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            if room["host_id"] != host_id:
                return None, "Apenas o anfitriao pode iniciar a corrida com bots."
            members = self._conn.execute(
                "SELECT * FROM room_members WHERE room_id = ?", (room_id,)
            ).fetchall()
            if not members:
                return None, "Sala sem participantes."
            self._conn.execute(
                "UPDATE rooms SET status = 'racing', bot_count = ? WHERE id = ?",
                (clean_bots, room_id),
            )
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            res = self._format_room_locked(updated, now)
            res["bot_count"] = clean_bots
            return res, None

    def get_peer_config_for_member(self, room_id: str, user_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            members = self._conn.execute(
                "SELECT * FROM room_members WHERE room_id = ? ORDER BY joined_at ASC", (room_id,)
            ).fetchall()
            me = next((m for m in members if m["user_id"] == user_id), None)
            if not me:
                return None, "Voce nao participa desta sala."
            peers = [
                f"{m['udp_host']}:{int(m['udp_port'])}"
                for m in members
                if m["user_id"] != user_id
            ]
            return {
                "room_code": room["code"],
                "local_udp_port": int(me["udp_port"]),
                "peers": peers,
            }, None

    def add_room_message(
        self,
        room_id: str,
        user_id: Optional[str],
        sender_name: str,
        message: str,
        is_system: bool = False,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        clean_msg = (message or "").strip()[:240]
        if not clean_msg:
            return None, "Mensagem vazia."
        now = time.time()
        with self._lock:
            room = self._conn.execute("SELECT id FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            if not is_system and user_id:
                member = self._conn.execute(
                    "SELECT 1 FROM room_members WHERE room_id = ? AND user_id = ?",
                    (room_id, user_id),
                ).fetchone()
                if not member:
                    return None, "Entre na sala para enviar mensagens no chat."
            cur = self._conn.execute(
                """
                INSERT INTO room_messages (room_id, user_id, sender_name, message, is_system, created_at)
                VALUES (?, ?, ?, ?, ?, ?)
                """,
                (room_id, user_id, sender_name, clean_msg, 1 if is_system else 0, now),
            )
            self._conn.commit()
            return {
                "id": int(cur.lastrowid),
                "room_id": room_id,
                "user_id": user_id,
                "sender_name": sender_name,
                "message": clean_msg,
                "is_system": bool(is_system),
                "created_at": now,
            }, None

    def list_room_messages(self, room_id: str, limit: int = 50) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT * FROM (
                    SELECT * FROM room_messages
                    WHERE room_id = ?
                    ORDER BY id DESC
                    LIMIT ?
                ) ORDER BY id ASC
                """,
                (room_id, max(1, min(100, int(limit)))),
            ).fetchall()
            return [
                {
                    "id": int(r["id"]),
                    "room_id": r["room_id"],
                    "user_id": r["user_id"],
                    "sender_name": r["sender_name"],
                    "message": r["message"],
                    "is_system": bool(r["is_system"]),
                    "created_at": float(r["created_at"]),
                }
                for r in rows
            ]

    def quick_matchmaking(
        self, user_id: str, udp_host: str = "127.0.0.1"
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        """Encontra a melhor sala publica aberta com vaga ou cria uma nova automaticamente."""
        with self._lock:
            already = self._conn.execute(
                "SELECT room_id FROM room_members WHERE user_id = ? LIMIT 1", (user_id,)
            ).fetchone()
            if already:
                existing_room = self.get_room(already["room_id"])
                if existing_room:
                    return {"action": "already_in_room", "room": existing_room}, None

            candidate = self._conn.execute(
                """
                SELECT r.id, COUNT(rm.user_id) AS cnt, r.max_players
                FROM rooms r
                LEFT JOIN room_members rm ON rm.room_id = r.id
                WHERE r.is_private = 0 AND r.status = 'waiting'
                GROUP BY r.id
                HAVING cnt < r.max_players
                ORDER BY cnt DESC, r.created_at ASC
                LIMIT 1
                """
            ).fetchone()

            if candidate:
                room, err = self.join_room(candidate["id"], user_id, udp_host=udp_host)
                if err or not room:
                    return None, err or "Falha ao entrar na sala."
                room, _ = self.set_room_ready(room["id"], user_id, True)
                return {"action": "joined", "room": room}, None

            room, err = self.create_room(
                host_id=user_id,
                name="Partida Rapida GT3",
                track_name=GT3_TRACKS[0],
                laps=3,
                max_players=6,
                is_private=False,
                udp_host=udp_host,
            )
            if err or not room:
                return None, err or "Falha ao criar sala rapida."
            return {"action": "created", "room": room}, None

    def send_invite(self, room_id: str, from_user_id: str, to_user_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        if from_user_id == to_user_id:
            return None, "Voce nao pode convidar a si mesmo."
        now = time.time()
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            is_member = self._conn.execute(
                "SELECT 1 FROM room_members WHERE room_id = ? AND user_id = ?", (room_id, from_user_id)
            ).fetchone()
            if not is_member:
                return None, "Voce precisa estar na sala para enviar convites."
            target = self._conn.execute("SELECT id, driver_name FROM users WHERE id = ?", (to_user_id,)).fetchone()
            if not target:
                return None, "Jogador convidado nao encontrado."
            sender = self._conn.execute("SELECT driver_name FROM users WHERE id = ?", (from_user_id,)).fetchone()

            invite_id = str(uuid.uuid4())
            self._conn.execute(
                """
                INSERT INTO invites (id, room_id, from_user_id, to_user_id, status, created_at)
                VALUES (?, ?, ?, ?, 'pending', ?)
                """,
                (invite_id, room_id, from_user_id, to_user_id, now),
            )
            self._conn.commit()
            return {
                "id": invite_id,
                "room_id": room_id,
                "room_code": room["code"],
                "room_name": room["name"],
                "track_name": room["track_name"],
                "laps": int(room["laps"]),
                "from_user_id": from_user_id,
                "from_driver_name": sender["driver_name"],
                "to_user_id": to_user_id,
                "status": "pending",
                "created_at": now,
            }, None

    def list_invites(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT i.*, r.code AS room_code, r.name AS room_name, r.track_name, r.laps,
                       u.driver_name AS from_driver_name, u.avatar AS from_avatar
                FROM invites i
                JOIN rooms r ON r.id = i.room_id
                JOIN users u ON u.id = i.from_user_id
                WHERE i.to_user_id = ? AND i.status = 'pending'
                ORDER BY i.created_at DESC
                """,
                (user_id,),
            ).fetchall()
            return [
                {
                    "id": r["id"],
                    "room_id": r["room_id"],
                    "room_code": r["room_code"],
                    "room_name": r["room_name"],
                    "track_name": r["track_name"],
                    "laps": int(r["laps"]),
                    "from_user_id": r["from_user_id"],
                    "from_driver_name": r["from_driver_name"],
                    "from_avatar": r["from_avatar"],
                    "status": r["status"],
                    "created_at": float(r["created_at"]),
                }
                for r in rows
            ]

    def respond_invite(
        self, invite_id: str, user_id: str, accept: bool, udp_host: str = "127.0.0.1"
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        with self._lock:
            inv = self._conn.execute(
                "SELECT * FROM invites WHERE id = ? AND to_user_id = ? AND status = 'pending'",
                (invite_id, user_id),
            ).fetchone()
            if not inv:
                return None, "Convite nao encontrado ou ja respondido."
            new_status = "accepted" if accept else "declined"
            self._conn.execute(
                "UPDATE invites SET status = ? WHERE id = ?", (new_status, invite_id)
            )
            self._conn.commit()
            if accept:
                room, err = self.join_room(inv["room_id"], user_id, udp_host=udp_host, allow_private=True)
                if err:
                    return None, err
                return {"status": "accepted", "room": room}, None
            return {"status": "declined", "invite_id": invite_id}, None

    # ------------------------------------------------------------------
    # 7. Sistema de Dinheiro, Recompensas e Historico de Corridas
    # ------------------------------------------------------------------

    def finish_room_race(
        self,
        room_id: str,
        actor_user_id: str,
        standings: List[Dict[str, Any]],
        match_id: Optional[str] = None,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        """Registra resultado da corrida e distribui creditos conforme a tabela configuravel."""
        if not standings:
            return None, "Informe as posicoes finais da corrida."

        now = time.time()
        rewards_table = load_rewards_table()
        clean_match_id = (match_id or f"{room_id}-{int(now * 1000)}").strip()

        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            if room["host_id"] != actor_user_id:
                return None, "Apenas o anfitriao da sala pode confirmar o resultado final."

            dup = self._conn.execute(
                "SELECT id FROM race_results WHERE match_id = ?", (clean_match_id,)
            ).fetchone()
            if dup:
                return None, "Resultado desta corrida ja foi contabilizado."

            result_id = str(uuid.uuid4())
            self._conn.execute(
                "INSERT INTO race_results (id, match_id, room_id, track_name, finished_at) VALUES (?, ?, ?, ?, ?)",
                (result_id, clean_match_id, room_id, room["track_name"], now),
            )

            # Calcula distribuicao do pote de apostas acumulado server-side (60% / 25% / 15%)
            prize_pool = int(room["prize_pool"]) if "prize_pool" in room.keys() else 0
            p1_pct = int(room["payout_p1"]) if "payout_p1" in room.keys() else 60
            p2_pct = int(room["payout_p2"]) if "payout_p2" in room.keys() else 25
            p3_pct = int(room["payout_p3"]) if "payout_p3" in room.keys() else 15
            valid_racers = [e for e in standings if str(e.get("user_id", "")).strip() and int(e.get("position", 0)) >= 1]
            racer_count = len(valid_racers)

            def bet_share_for_pos(pos: int) -> int:
                if prize_pool <= 0:
                    return 0
                if racer_count <= 1:
                    return prize_pool if pos == 1 else 0
                if racer_count == 2:
                    if pos == 1:
                        return int(round(prize_pool * 0.70))
                    if pos == 2:
                        return prize_pool - int(round(prize_pool * 0.70))
                    return 0
                if pos == 1:
                    return int(round(prize_pool * (p1_pct / 100.0)))
                if pos == 2:
                    return int(round(prize_pool * (p2_pct / 100.0)))
                if pos == 3:
                    return max(0, prize_pool - int(round(prize_pool * (p1_pct / 100.0))) - int(round(prize_pool * (p2_pct / 100.0))))
                return 0

            seen_users = set()
            payouts = []
            for entry in standings:
                uid = str(entry.get("user_id", "")).strip()
                pos = int(entry.get("position", 0))
                if not uid or uid in seen_users or pos < 1:
                    continue
                u_row = self._conn.execute("SELECT * FROM users WHERE id = ?", (uid,)).fetchone()
                if not u_row:
                    continue
                seen_users.add(uid)
                base_credits = reward_for_position(pos, rewards_table)
                bet_bonus = bet_share_for_pos(pos)
                credits_awarded = base_credits + bet_bonus
                xp_awarded = xp_for_position(pos)
                new_credits = int(u_row["credits"]) + credits_awarded
                new_xp = int(u_row["xp"]) + xp_awarded
                new_level = compute_level(new_xp)
                new_wins = int(u_row["wins"]) + (1 if pos == 1 else 0)
                new_races = int(u_row["races"]) + 1
                new_podiums = int(u_row["podiums"]) + (1 if pos <= 3 else 0)
                cur_sr = int(u_row["skill_rating"]) if "skill_rating" in u_row.keys() else 1000
                cur_pts = int(u_row["season_points"]) if "season_points" in u_row.keys() else 0
                sr_delta = 35 if pos == 1 else (18 if pos == 2 else (8 if pos == 3 else -12))
                new_sr = max(500, cur_sr + sr_delta)
                new_pts = cur_pts + int(TOURNAMENT_POINTS_TABLE.get(pos, 1))
                new_playtime = (int(u_row["play_time_seconds"]) if "play_time_seconds" in u_row.keys() else 0) + max(60, int(room["laps"]) * 75)

                self._conn.execute(
                    """
                    UPDATE users
                    SET credits = ?, xp = ?, level = ?, wins = ?, races = ?, podiums = ?,
                        skill_rating = ?, season_points = ?, play_time_seconds = ?,
                        reputation = MIN(100, reputation + 2)
                    WHERE id = ?
                    """,
                    (new_credits, new_xp, new_level, new_wins, new_races, new_podiums, new_sr, new_pts, new_playtime, uid),
                )
                self._record_tx_locked(
                    uid,
                    "race_payout",
                    credits_awarded,
                    new_credits,
                    result_id,
                    f"Posicao #{pos} em {room['track_name']}" + (f" (+Cr.{bet_bonus} aposta)" if bet_bonus > 0 else ""),
                )
                self._unlock_achievement_locked(uid, "first_race", "Primeira Corrida Online")
                if new_wins >= 1:
                    self._unlock_achievement_locked(uid, "first_win", "Primeira Vitoria Online")
                if new_wins >= 5:
                    self._unlock_achievement_locked(uid, "champion_5", "Pentacampeao Online")
                if bet_bonus > 0:
                    self._unlock_achievement_locked(uid, "high_roller", "Vencedor de Aposta")
                if new_races >= 10:
                    self._unlock_achievement_locked(uid, "veteran_10", "Piloto Veterano (10 Corridas)")

                self._conn.execute(
                    """
                    INSERT INTO race_result_entries (result_id, user_id, position, car_id, credits_awarded, xp_awarded)
                    VALUES (?, ?, ?, ?, ?, ?)
                    """,
                    (result_id, uid, pos, u_row["equipped_car_id"], credits_awarded, xp_awarded),
                )
                payouts.append(
                    {
                        "user_id": uid,
                        "driver_name": u_row["driver_name"],
                        "position": pos,
                        "base_credits": base_credits,
                        "bet_bonus": bet_bonus,
                        "credits_awarded": credits_awarded,
                        "xp_awarded": xp_awarded,
                        "new_credits": new_credits,
                        "new_level": new_level,
                        "new_skill_rating": new_sr,
                        "division": compute_division(new_sr),
                    }
                )

            if not payouts:
                self._conn.rollback()
                return None, "Nenhum jogador valido encontrado na classificacao informada."

            self._conn.execute("UPDATE rooms SET status = 'waiting', prize_pool = 0 WHERE id = ?", (room_id,))
            self._conn.execute(
                "UPDATE room_members SET ready = CASE WHEN user_id = ? THEN 1 ELSE 0 END, entry_paid = 0 WHERE room_id = ?",
                (room["host_id"], room_id),
            )
            self._conn.commit()
            payouts.sort(key=lambda item: item["position"])
            return {
                "result_id": result_id,
                "match_id": clean_match_id,
                "track_name": room["track_name"],
                "prize_pool_distributed": prize_pool,
                "payouts": payouts,
            }, None

    # ------------------------------------------------------------------
    # 8. Loja, Garagem e Rankings
    # ------------------------------------------------------------------

    def list_shop(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            owned = {
                r["car_id"]
                for r in self._conn.execute(
                    "SELECT car_id FROM garage_cars WHERE user_id = ?", (user_id,)
                ).fetchall()
            }
            items = []
            for car in CAR_CATALOG:
                item = dict(car)
                item["owned"] = car["id"] in owned
                items.append(item)
            return items

    def buy_car(
        self, user_id: str, car_id: str, custom_color: Optional[str] = None
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        car = CAR_CATALOG_BY_ID.get(car_id)
        if not car:
            return None, "Carro nao encontrado na loja."

        now = time.time()
        price = int(car["price"])
        color = (custom_color or str(car["color"])).strip() or str(car["color"])

        with self._lock:
            user = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            if not user:
                return None, "Conta nao encontrada."
            already = self._conn.execute(
                "SELECT 1 FROM garage_cars WHERE user_id = ? AND car_id = ?", (user_id, car_id)
            ).fetchone()
            if already:
                return None, "Voce ja possui este carro na garagem."
            if int(user["credits"]) < price:
                return None, f"Creditos insuficientes. Necessario: {price:,} Cr.".replace(",", ".")

            new_credits = int(user["credits"]) - price
            self._conn.execute(
                "UPDATE users SET credits = ? WHERE id = ?", (new_credits, user_id)
            )
            self._conn.execute(
                "INSERT INTO garage_cars (user_id, car_id, custom_color, acquired_at) VALUES (?, ?, ?, ?)",
                (user_id, car_id, color, now),
            )
            self._record_tx_locked(user_id, "shop_car", -price, new_credits, car_id, f"Compra: {car['name']}")
            car_cnt = self._conn.execute("SELECT COUNT(*) AS c FROM garage_cars WHERE user_id = ?", (user_id,)).fetchone()["c"]
            if int(car_cnt) >= 3:
                self._unlock_achievement_locked(user_id, "collector_3", "Colecionador (3 Carros)")
            self._conn.commit()
            return {
                "bought": True,
                "car": dict(car),
                "credits": new_credits,
            }, None

    def list_garage(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            user = self._conn.execute(
                "SELECT equipped_car_id FROM users WHERE id = ?", (user_id,)
            ).fetchone()
            equipped_id = user["equipped_car_id"] if user else STARTER_CAR_ID
            rows = self._conn.execute(
                "SELECT * FROM garage_cars WHERE user_id = ? ORDER BY acquired_at DESC",
                (user_id,),
            ).fetchall()
            garage = []
            for r in rows:
                meta = self._car_meta(r["car_id"])
                garage.append(
                    {
                        "garage_entry_id": int(r["id"]),
                        "car_id": r["car_id"],
                        "name": meta["name"],
                        "brand": meta["brand"],
                        "category": meta["category"],
                        "drivetrain": meta["drivetrain"],
                        "hp": meta["hp"],
                        "price": meta["price"],
                        "custom_color": r["custom_color"],
                        "equipped": r["car_id"] == equipped_id,
                        "acquired_at": float(r["acquired_at"]),
                    }
                )
            return garage

    def equip_car(self, user_id: str, car_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            owned = self._conn.execute(
                "SELECT 1 FROM garage_cars WHERE user_id = ? AND car_id = ?", (user_id, car_id)
            ).fetchone()
            if not owned:
                return None, "Voce nao possui este carro na sua garagem."
            self._conn.execute(
                "UPDATE users SET equipped_car_id = ? WHERE id = ?", (car_id, user_id)
            )
            self._conn.execute(
                "UPDATE room_members SET car_id = ? WHERE user_id = ?", (car_id, user_id)
            )
            self._conn.commit()
            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            return self._format_user_public_locked(row, now), None

    def get_rankings(self, sort_by: str = "wins") -> List[Dict[str, Any]]:
        now = time.time()
        order_map = {
            "wins": "wins DESC, podiums DESC, skill_rating DESC, xp DESC",
            "skill": "skill_rating DESC, wins DESC, podiums DESC",
            "points": "season_points DESC, wins DESC, skill_rating DESC",
            "level": "xp DESC, wins DESC, credits DESC",
            "credits": "credits DESC, wins DESC, xp DESC",
            "races": "races DESC, wins DESC, xp DESC",
        }
        order_clause = order_map.get(sort_by, order_map["wins"])
        with self._lock:
            rows = self._conn.execute(
                f"SELECT * FROM users ORDER BY {order_clause} LIMIT 100"
            ).fetchall()
            ranked = []
            for idx, r in enumerate(rows, start=1):
                item = self._format_user_public_locked(r, now)
                item["rank"] = idx
                ranked.append(item)
            return ranked

    # ------------------------------------------------------------------
    # 9. Expansao Completa: Revanche, Loja de Itens, Social, Perfil & Campeonatos
    # ------------------------------------------------------------------

    def rematch_room(self, room_id: str, host_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            room = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            if not room:
                return None, "Sala nao encontrada."
            if room["host_id"] != host_id:
                return None, "Apenas o anfitriao pode iniciar revanche."
            self._conn.execute(
                "UPDATE rooms SET status = 'waiting', rematch_count = rematch_count + 1 WHERE id = ?",
                (room_id,),
            )
            self._conn.execute(
                "UPDATE room_members SET ready = CASE WHEN user_id = ? THEN 1 ELSE 0 END WHERE room_id = ?",
                (host_id, room_id),
            )
            self._conn.commit()
            updated = self._conn.execute("SELECT * FROM rooms WHERE id = ?", (room_id,)).fetchone()
            return self._format_room_locked(updated, now), None

    def list_shop_items(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            owned = {
                r["item_id"]
                for r in self._conn.execute(
                    "SELECT item_id FROM user_inventory WHERE user_id = ?", (user_id,)
                ).fetchall()
            }
            out = []
            for it in SHOP_ITEMS:
                row = dict(it)
                row["owned"] = it["id"] in owned
                out.append(row)
            return out

    def buy_shop_item(self, user_id: str, item_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        item = SHOP_ITEMS_BY_ID.get(item_id)
        if not item:
            return None, "Item nao encontrado na loja."
        price = int(item["price"])
        now = time.time()
        with self._lock:
            user = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            if not user:
                return None, "Conta nao encontrada."
            exists = self._conn.execute(
                "SELECT 1 FROM user_inventory WHERE user_id = ? AND item_id = ?", (user_id, item_id)
            ).fetchone()
            if exists:
                return None, "Voce ja possui este item no inventario."
            if int(user["credits"]) < price:
                return None, f"Creditos insuficientes. Necessario: Cr. {price}."
            new_bal = int(user["credits"]) - price
            self._conn.execute("UPDATE users SET credits = ? WHERE id = ?", (new_bal, user_id))
            self._conn.execute(
                "INSERT INTO user_inventory (user_id, item_id, category, acquired_at) VALUES (?, ?, ?, ?)",
                (user_id, item_id, str(item["category"]), now),
            )
            self._record_tx_locked(user_id, "shop_item", -price, new_bal, item_id, f"Compra: {item['name']}")
            self._conn.commit()
            return {"bought": True, "item": dict(item), "credits": new_bal}, None

    def list_inventory(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM user_inventory WHERE user_id = ? ORDER BY acquired_at DESC", (user_id,)
            ).fetchall()
            out = []
            for r in rows:
                meta = SHOP_ITEMS_BY_ID.get(r["item_id"], {"name": r["item_id"], "desc": "", "price": 0})
                out.append(
                    {
                        "item_id": r["item_id"],
                        "name": meta["name"],
                        "category": r["category"],
                        "desc": meta.get("desc", ""),
                        "acquired_at": float(r["acquired_at"]),
                    }
                )
            return out

    def list_transactions(self, user_id: str, limit: int = 20) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM credit_transactions WHERE user_id = ? ORDER BY id DESC LIMIT ?",
                (user_id, max(1, min(100, int(limit)))),
            ).fetchall()
            return [
                {
                    "id": int(r["id"]),
                    "tx_type": r["tx_type"],
                    "amount": int(r["amount"]),
                    "balance_after": int(r["balance_after"]),
                    "ref_id": r["ref_id"],
                    "description": r["description"],
                    "created_at": float(r["created_at"]),
                }
                for r in rows
            ]

    def search_players(self, query: str, limit: int = 20) -> List[Dict[str, Any]]:
        q = (query or "").strip()
        now = time.time()
        with self._lock:
            if not q:
                return self.list_players(only_online=False)[:limit]
            like = f"%{q}%"
            rows = self._conn.execute(
                "SELECT * FROM users WHERE driver_name LIKE ? OR username LIKE ? ORDER BY last_seen_at DESC LIMIT ?",
                (like, like, max(1, min(50, int(limit)))),
            ).fetchall()
            return [self._format_user_public_locked(r, now) for r in rows]

    def block_user(self, user_id: str, target_id: str) -> Tuple[bool, Optional[str]]:
        if user_id == target_id:
            return False, "Voce nao pode bloquear a si mesmo."
        with self._lock:
            target = self._conn.execute("SELECT id FROM users WHERE id = ?", (target_id,)).fetchone()
            if not target:
                return False, "Jogador nao encontrado."
            self._conn.execute(
                "INSERT OR IGNORE INTO blocked_users (user_id, blocked_id, created_at) VALUES (?, ?, ?)",
                (user_id, target_id, time.time()),
            )
            self._conn.execute(
                """
                DELETE FROM friendships
                WHERE (requester_id = ? AND addressee_id = ?) OR (requester_id = ? AND addressee_id = ?)
                """,
                (user_id, target_id, target_id, user_id),
            )
            self._conn.commit()
            return True, None

    def unblock_user(self, user_id: str, target_id: str) -> bool:
        with self._lock:
            cur = self._conn.execute(
                "DELETE FROM blocked_users WHERE user_id = ? AND blocked_id = ?", (user_id, target_id)
            )
            self._conn.commit()
            return cur.rowcount > 0

    def list_blocked(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT b.blocked_id, u.driver_name, u.username
                FROM blocked_users b
                JOIN users u ON u.id = b.blocked_id
                WHERE b.user_id = ?
                ORDER BY b.created_at DESC
                """,
                (user_id,),
            ).fetchall()
            return [{"id": r["blocked_id"], "driver_name": r["driver_name"], "username": r["username"]} for r in rows]

    def send_private_message(
        self, from_user_id: str, to_user_id: str, message: str
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        if from_user_id == to_user_id:
            return None, "Nao e possivel enviar DM para si mesmo."
        clean = (message or "").strip()[:240]
        if not clean:
            return None, "Mensagem vazia."
        now = time.time()
        with self._lock:
            blocked = self._conn.execute(
                "SELECT 1 FROM blocked_users WHERE (user_id = ? AND blocked_id = ?) OR (user_id = ? AND blocked_id = ?)",
                (from_user_id, to_user_id, to_user_id, from_user_id),
            ).fetchone()
            if blocked:
                return None, "Nao e possivel enviar mensagem para usuario bloqueado."
            target = self._conn.execute("SELECT driver_name FROM users WHERE id = ?", (to_user_id,)).fetchone()
            sender = self._conn.execute("SELECT driver_name FROM users WHERE id = ?", (from_user_id,)).fetchone()
            if not target or not sender:
                return None, "Jogador nao encontrado."
            cur = self._conn.execute(
                "INSERT INTO private_messages (from_user_id, to_user_id, message, created_at) VALUES (?, ?, ?, ?)",
                (from_user_id, to_user_id, clean, now),
            )
            self._conn.commit()
            return {
                "id": int(cur.lastrowid),
                "from_user_id": from_user_id,
                "from_driver_name": sender["driver_name"],
                "to_user_id": to_user_id,
                "to_driver_name": target["driver_name"],
                "message": clean,
                "created_at": now,
            }, None

    def list_private_messages(self, user_id: str, peer_id: Optional[str] = None, limit: int = 20) -> List[Dict[str, Any]]:
        with self._lock:
            if peer_id:
                rows = self._conn.execute(
                    """
                    SELECT pm.*, uf.driver_name AS from_name, ut.driver_name AS to_name
                    FROM private_messages pm
                    JOIN users uf ON uf.id = pm.from_user_id
                    JOIN users ut ON ut.id = pm.to_user_id
                    WHERE (pm.from_user_id = ? AND pm.to_user_id = ?) OR (pm.from_user_id = ? AND pm.to_user_id = ?)
                    ORDER BY pm.id DESC LIMIT ?
                    """,
                    (user_id, peer_id, peer_id, user_id, max(1, min(50, int(limit)))),
                ).fetchall()
            else:
                rows = self._conn.execute(
                    """
                    SELECT pm.*, uf.driver_name AS from_name, ut.driver_name AS to_name
                    FROM private_messages pm
                    JOIN users uf ON uf.id = pm.from_user_id
                    JOIN users ut ON ut.id = pm.to_user_id
                    WHERE pm.from_user_id = ? OR pm.to_user_id = ?
                    ORDER BY pm.id DESC LIMIT ?
                    """,
                    (user_id, user_id, max(1, min(50, int(limit)))),
                ).fetchall()
            return [
                {
                    "id": int(r["id"]),
                    "from_user_id": r["from_user_id"],
                    "from_driver_name": r["from_name"],
                    "to_user_id": r["to_user_id"],
                    "to_driver_name": r["to_name"],
                    "message": r["message"],
                    "created_at": float(r["created_at"]),
                }
                for r in reversed(rows)
            ]

    def report_user(self, reporter_id: str, target_id: str, reason: str) -> Tuple[bool, Optional[str]]:
        if reporter_id == target_id:
            return False, "Voce nao pode denunciar a si mesmo."
        clean = (reason or "Conduta antidesportiva").strip()[:160]
        with self._lock:
            target = self._conn.execute("SELECT id FROM users WHERE id = ?", (target_id,)).fetchone()
            if not target:
                return False, "Jogador nao encontrado."
            self._conn.execute(
                "INSERT INTO user_reports (reporter_id, target_id, reason, created_at) VALUES (?, ?, ?, ?)",
                (reporter_id, target_id, clean, time.time()),
            )
            self._conn.execute(
                "UPDATE users SET reputation = MAX(0, reputation - 5) WHERE id = ?", (target_id,)
            )
            self._conn.commit()
            return True, None

    def update_avatar(self, user_id: str, avatar_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        if not any(a["id"] == avatar_id for a in AVATARS):
            return None, "Avatar invalido."
        now = time.time()
        with self._lock:
            self._conn.execute("UPDATE users SET avatar = ? WHERE id = ?", (avatar_id, user_id))
            self._conn.commit()
            row = self._conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
            return (self._format_user_public_locked(row, now), None) if row else (None, "Usuario nao encontrado.")

    def get_race_history(self, user_id: str, limit: int = 15) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT e.position, e.car_id, e.credits_awarded, e.xp_awarded, r.track_name, r.finished_at
                FROM race_result_entries e
                JOIN race_results r ON r.id = e.result_id
                WHERE e.user_id = ?
                ORDER BY r.finished_at DESC
                LIMIT ?
                """,
                (user_id, max(1, min(50, int(limit)))),
            ).fetchall()
            out = []
            for r in rows:
                car = self._car_meta(r["car_id"])
                out.append(
                    {
                        "track_name": r["track_name"],
                        "position": int(r["position"]),
                        "car_name": car["name"],
                        "credits_awarded": int(r["credits_awarded"]),
                        "xp_awarded": int(r["xp_awarded"]),
                        "finished_at": float(r["finished_at"]),
                    }
                )
            return out

    def list_achievements(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT code, title, unlocked_at FROM user_achievements WHERE user_id = ? ORDER BY unlocked_at DESC",
                (user_id,),
            ).fetchall()
            return [{"code": r["code"], "title": r["title"], "unlocked_at": float(r["unlocked_at"])} for r in rows]

    def list_tournaments(self, user_id: str) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute("SELECT * FROM tournaments ORDER BY created_at DESC LIMIT 20").fetchall()
            out = []
            for t in rows:
                entries = self._conn.execute(
                    """
                    SELECT te.user_id, te.points, u.driver_name
                    FROM tournament_entries te
                    JOIN users u ON u.id = te.user_id
                    WHERE te.tournament_id = ?
                    ORDER BY te.points DESC, te.joined_at ASC
                    """,
                    (t["id"],),
                ).fetchall()
                joined = any(e["user_id"] == user_id for e in entries)
                tracks = [x.strip() for x in str(t["tracks_csv"]).split(",") if x.strip()]
                out.append(
                    {
                        "id": t["id"],
                        "name": t["name"],
                        "entry_fee": int(t["entry_fee"]),
                        "prize_pool": int(t["prize_pool"]),
                        "tracks": tracks,
                        "max_players": int(t["max_players"]),
                        "participant_count": len(entries),
                        "status": t["status"],
                        "current_round": int(t["current_round"]),
                        "joined": joined,
                        "standings": [{"user_id": e["user_id"], "driver_name": e["driver_name"], "points": int(e["points"])} for e in entries],
                    }
                )
            return out

    def create_tournament(
        self,
        host_id: str,
        name: str,
        entry_fee: int = 2000,
        tracks: Optional[List[str]] = None,
        max_players: int = 8,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        clean_name = (name or "Campeonato GT3").strip()[:48] or "Campeonato GT3"
        fee = max(0, min(50000, int(entry_fee)))
        valid_tracks = [t for t in (tracks or GT3_TRACKS[:3]) if t in GT3_TRACKS]
        if not valid_tracks:
            valid_tracks = list(GT3_TRACKS[:3])
        max_p = max(2, min(16, int(max_players)))
        now = time.time()
        with self._lock:
            user = self._conn.execute("SELECT credits FROM users WHERE id = ?", (host_id,)).fetchone()
            if not user:
                return None, "Usuario nao encontrado."
            if fee > 0 and int(user["credits"]) < fee:
                return None, f"Creditos insuficientes para taxa de inscricao (Cr. {fee})."
            tid = f"tourn-{secrets.token_hex(4)}"
            if fee > 0:
                new_bal = int(user["credits"]) - fee
                self._conn.execute("UPDATE users SET credits = ? WHERE id = ?", (new_bal, host_id))
                self._record_tx_locked(host_id, "tournament_entry", -fee, new_bal, tid, f"Inscricao {clean_name}")
            self._conn.execute(
                """
                INSERT INTO tournaments (id, name, host_id, entry_fee, prize_pool, tracks_csv, max_players, status, current_round, created_at)
                VALUES (?, ?, ?, ?, ?, ?, ?, 'open', 1, ?)
                """,
                (tid, clean_name, host_id, fee, max(10000, fee * 4), ",".join(valid_tracks), max_p, now),
            )
            self._conn.execute(
                "INSERT INTO tournament_entries (tournament_id, user_id, points, joined_at) VALUES (?, ?, 0, ?)",
                (tid, host_id, now),
            )
            self._conn.commit()
            for t in self.list_tournaments(host_id):
                if t["id"] == tid:
                    return t, None
            return None, "Falha ao carregar campeonato criado."

    def join_tournament(self, user_id: str, tournament_id: str) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
        now = time.time()
        with self._lock:
            t = self._conn.execute("SELECT * FROM tournaments WHERE id = ?", (tournament_id,)).fetchone()
            if not t:
                return None, "Campeonato nao encontrado."
            if t["status"] != "open":
                return None, "Inscricoes encerradas para este campeonato."
            already = self._conn.execute(
                "SELECT 1 FROM tournament_entries WHERE tournament_id = ? AND user_id = ?",
                (tournament_id, user_id),
            ).fetchone()
            if already:
                return None, "Voce ja esta inscrito neste campeonato."
            cnt = self._conn.execute(
                "SELECT COUNT(*) AS c FROM tournament_entries WHERE tournament_id = ?", (tournament_id,)
            ).fetchone()["c"]
            if int(cnt) >= int(t["max_players"]):
                return None, "Campeonato lotado."
            fee = int(t["entry_fee"])
            u = self._conn.execute("SELECT credits FROM users WHERE id = ?", (user_id,)).fetchone()
            if not u or int(u["credits"]) < fee:
                return None, f"Creditos insuficientes (necessario Cr. {fee})."
            if fee > 0:
                new_bal = int(u["credits"]) - fee
                self._conn.execute("UPDATE users SET credits = ? WHERE id = ?", (new_bal, user_id))
                self._conn.execute(
                    "UPDATE tournaments SET prize_pool = prize_pool + ? WHERE id = ?", (fee, tournament_id)
                )
                self._record_tx_locked(user_id, "tournament_entry", -fee, new_bal, tournament_id, f"Inscricao {t['name']}")
            self._conn.execute(
                "INSERT INTO tournament_entries (tournament_id, user_id, points, joined_at) VALUES (?, ?, 0, ?)",
                (tournament_id, user_id, now),
            )
            self._conn.commit()
            for item in self.list_tournaments(user_id):
                if item["id"] == tournament_id:
                    return item, None
            return None, "Erro ao confirmar inscricao."
