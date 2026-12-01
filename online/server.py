"""Servidor HTTP + SSE do Hub Online para o Gran Turismo 3 Recompilado."""

from __future__ import annotations

import argparse
import json
import mimetypes
import os
import queue
import socket
import threading
import time
import urllib.parse
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Tuple

from .config import (
    AVATARS,
    DEFAULT_DB_PATH,
    DEFAULT_HOST,
    DEFAULT_PORT,
    GT3_TRACKS,
    WEB_DIR,
    load_rewards_table,
)
from .db import OnlineDatabase
from .launcher_bridge import build_gt3_launch_spec, launch_gt3_instance


class UDPRelayServer:
    """Relay UDP leve para tunelar pacotes GT3 i.Link atraves de NAT/CGNAT sem VPN."""

    def __init__(self, host: str = "0.0.0.0", port: int = 13940) -> None:
        self.host = host
        self.port = port
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 262144)
            self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 262144)
        except OSError:
            pass
        self._sock.bind((host, port))
        self._sock.settimeout(0.5)
        self.bound_port = int(self._sock.getsockname()[1])
        self._running = False
        self._thread: Optional[threading.Thread] = None
        self._peers: Dict[Tuple[str, int], float] = {}
        self._last_prune: float = 0.0

    def start(self) -> None:
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._running = False
        try:
            self._sock.close()
        except OSError:
            pass
        if self._thread:
            self._thread.join(timeout=2.0)

    def _loop(self) -> None:
        while self._running:
            try:
                data, addr = self._sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            if len(data) < 16 or data[0:3] != b"GT3":
                continue
            now = time.monotonic()
            self._peers[addr] = now
            if (now - self._last_prune) >= 2.0:
                self._last_prune = now
                stale = [ep for ep, seen in self._peers.items() if (now - seen) > 25.0]
                for ep in stale:
                    self._peers.pop(ep, None)
            for ep in self._peers:
                if ep != addr:
                    try:
                        self._sock.sendto(data, ep)
                    except OSError:
                        pass


class EventBroker:
    """Broker pub/sub em memoria para notificacoes em tempo real via SSE."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._subscribers: Dict[str, List[queue.Queue]] = {}

    def subscribe(self, user_id: str) -> queue.Queue:
        q: queue.Queue = queue.Queue(maxsize=64)
        with self._lock:
            self._subscribers.setdefault(user_id, []).append(q)
        return q

    def unsubscribe(self, user_id: str, q: queue.Queue) -> None:
        with self._lock:
            lst = self._subscribers.get(user_id)
            if lst and q in lst:
                lst.remove(q)
                if not lst:
                    self._subscribers.pop(user_id, None)

    def publish(self, user_id: str, event_type: str, payload: Dict[str, Any]) -> None:
        message = {"type": event_type, "data": payload}
        with self._lock:
            targets = list(self._subscribers.get(user_id, []))
        for q in targets:
            try:
                q.put_nowait(message)
            except queue.Full:
                try:
                    q.get_nowait()
                    q.put_nowait(message)
                except queue.Empty:
                    pass

    def publish_many(self, user_ids: Iterable[str], event_type: str, payload: Dict[str, Any]) -> None:
        for uid in set(user_ids):
            self.publish(uid, event_type, payload)

    def publish_all(self, event_type: str, payload: Dict[str, Any]) -> None:
        with self._lock:
            all_ids = list(self._subscribers.keys())
        self.publish_many(all_ids, event_type, payload)


class GT3OnlineServer(ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(
        self,
        server_address: Tuple[str, int],
        db_path: Path = DEFAULT_DB_PATH,
        web_dir: Path = WEB_DIR,
    ) -> None:
        self.db = OnlineDatabase(db_path=db_path)
        self.broker = EventBroker()
        self.web_dir = Path(web_dir).resolve()
        super().__init__(server_address, GT3OnlineHandler)

    def server_close(self) -> None:
        super().server_close()
        self.db.close()


class GT3OnlineHandler(BaseHTTPRequestHandler):
    server: GT3OnlineServer

    def log_message(self, format: str, *args: Any) -> None:
        return

    # ------------------------------------------------------------------
    # Utilitarios HTTP
    # ------------------------------------------------------------------

    def _send_json(self, status: int, payload: Any) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _read_json_body(self) -> Dict[str, Any]:
        length = int(self.headers.get("Content-Length", "0") or "0")
        if length <= 0:
            return {}
        raw = self.rfile.read(min(length, 1024 * 1024))
        try:
            data = json.loads(raw.decode("utf-8"))
            return data if isinstance(data, dict) else {}
        except (UnicodeDecodeError, json.JSONDecodeError):
            return {}

    def _extract_token(self, query: Dict[str, List[str]]) -> str:
        auth_header = self.headers.get("Authorization", "")
        if auth_header.startswith("Bearer "):
            return auth_header[7:].strip()
        if "token" in query and query["token"]:
            return query["token"][0].strip()
        return ""

    def _client_ip(self) -> str:
        return self.client_address[0] if self.client_address else "127.0.0.1"

    def _require_user(self, query: Dict[str, List[str]]) -> Optional[Dict[str, Any]]:
        token = self._extract_token(query)
        user = self.server.db.get_session_user(token, client_ip=self._client_ip())
        if not user:
            self._send_json(HTTPStatus.UNAUTHORIZED, {"error": "Sessao expirada ou nao autenticada."})
            return None
        return user

    def _serve_static(self, rel_path: str) -> None:
        if rel_path in ("", "/"):
            rel_path = "/index.html"
        target = (self.server.web_dir / rel_path.lstrip("/")).resolve()
        if not str(target).startswith(str(self.server.web_dir)) or not target.is_file():
            self._send_json(HTTPStatus.NOT_FOUND, {"error": "Arquivo nao encontrado."})
            return
        mime, _ = mimetypes.guess_type(str(target))
        content = target.read_bytes()
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", f"{mime or 'application/octet-stream'}; charset=utf-8")
        self.send_header("Content-Length", str(len(content)))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        self.wfile.write(content)

    def _handle_sse(self, user: Dict[str, Any]) -> None:
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "keep-alive")
        self.end_headers()

        q = self.server.broker.subscribe(user["id"])
        try:
            hello = json.dumps({"type": "connected", "data": {"user_id": user["id"]}})
            self.wfile.write(f"data: {hello}\n\n".encode("utf-8"))
            self.wfile.flush()
            while True:
                try:
                    msg = q.get(timeout=15.0)
                    encoded = json.dumps(msg, ensure_ascii=False)
                    self.wfile.write(f"data: {encoded}\n\n".encode("utf-8"))
                    self.wfile.flush()
                except queue.Empty:
                    self.wfile.write(b": ping\n\n")
                    self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
            pass
        finally:
            self.server.broker.unsubscribe(user["id"], q)

    # ------------------------------------------------------------------
    # Roteamento GET / POST / PATCH / DELETE
    # ------------------------------------------------------------------

    def do_GET(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query)

        if not path.startswith("/api/"):
            self._serve_static(path)
            return

        if path == "/api/meta":
            self._send_json(
                HTTPStatus.OK,
                {
                    "avatars": AVATARS,
                    "tracks": GT3_TRACKS,
                    "rewards": load_rewards_table(),
                },
            )
            return

        if path == "/api/config/rewards":
            self._send_json(HTTPStatus.OK, load_rewards_table())
            return

        if path == "/api/events":
            user = self._require_user(query)
            if user:
                self._handle_sse(user)
            return

        user = self._require_user(query)
        if not user:
            return

        if path == "/api/profile":
            profile = self.server.db.get_public_profile(user["id"])
            self._send_json(HTTPStatus.OK, {"user": profile})
            return

        if path == "/api/players/online":
            only_online = query.get("only_online", ["0"])[0] == "1"
            players = self.server.db.list_players(only_online=only_online)
            self._send_json(HTTPStatus.OK, {"players": players})
            return

        if path.startswith("/api/players/"):
            target_id = path.split("/api/players/", 1)[1].strip("/")
            profile = self.server.db.get_public_profile(target_id)
            if not profile:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "Jogador nao encontrado."})
                return
            self._send_json(HTTPStatus.OK, {"player": profile})
            return

        if path == "/api/friends":
            self._send_json(HTTPStatus.OK, self.server.db.list_friends(user["id"]))
            return

        if path == "/api/rooms":
            self._send_json(HTTPStatus.OK, {"rooms": self.server.db.list_rooms(user["id"])})
            return

        if path.startswith("/api/rooms/"):
            parts = path.strip("/").split("/")
            if len(parts) == 4 and parts[3] == "chat":
                room_id = parts[2]
                msgs = self.server.db.list_room_messages(room_id)
                self._send_json(HTTPStatus.OK, {"messages": msgs})
                return
            room_id = path.split("/api/rooms/", 1)[1].strip("/")
            room = self.server.db.get_room(room_id)
            if not room:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "Sala nao encontrada."})
                return
            self._send_json(HTTPStatus.OK, {"room": room})
            return

        if path == "/api/invites":
            self._send_json(HTTPStatus.OK, {"invites": self.server.db.list_invites(user["id"])})
            return

        if path == "/api/shop":
            self._send_json(
                HTTPStatus.OK,
                {"cars": self.server.db.list_shop(user["id"]), "credits": user["credits"]},
            )
            return

        if path == "/api/garage":
            self._send_json(HTTPStatus.OK, {"cars": self.server.db.list_garage(user["id"])})
            return

        if path == "/api/rankings":
            sort_by = query.get("sort", ["wins"])[0]
            self._send_json(HTTPStatus.OK, {"rankings": self.server.db.get_rankings(sort_by=sort_by)})
            return

        if path == "/api/native/state":
            self._handle_native_state(user)
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Rota nao encontrada."})

    def do_POST(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query)
        body = self._read_json_body()

        if path == "/api/auth/register":
            result, err = self.server.db.register_user(
                username=str(body.get("username", "")),
                driver_name=str(body.get("driver_name", "")),
                password=str(body.get("password", "")),
                avatar=str(body.get("avatar", "helmet_red")),
                client_ip=self._client_ip(),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._send_json(HTTPStatus.CREATED, result)
            return

        if path == "/api/auth/login":
            result, err = self.server.db.login_user(
                username=str(body.get("username", "")),
                password=str(body.get("password", "")),
                client_ip=self._client_ip(),
            )
            if err:
                self._send_json(HTTPStatus.UNAUTHORIZED, {"error": err})
                return
            self._send_json(HTTPStatus.OK, result)
            return

        if path == "/api/auth/guest":
            result, err = self.server.db.create_guest_user(client_ip=self._client_ip())
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._send_json(HTTPStatus.CREATED, result)
            return

        if path == "/api/native/auth":
            self._handle_native_auth(body)
            return

        if path == "/api/auth/recover":
            result, err = self.server.db.recover_password(
                username=str(body.get("username", "")),
                recovery_code=str(body.get("recovery_code", "")),
                new_password=str(body.get("new_password", "")),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._send_json(HTTPStatus.OK, result)
            return

        if path == "/api/auth/logout":
            token = self._extract_token(query)
            self.server.db.logout_session(token)
            self._send_json(HTTPStatus.OK, {"logged_out": True})
            return

        user = self._require_user(query)
        if not user:
            return

        if path == "/api/heartbeat":
            self._send_json(HTTPStatus.OK, {"online": True, "user": user})
            return

        if path == "/api/friends/request":
            target_id = str(body.get("target_user_id", "")).strip()
            res, err = self.server.db.send_friend_request(user["id"], target_id)
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self.server.broker.publish(
                target_id,
                "friend_request",
                {"from_user_id": user["id"], "from_driver_name": user["driver_name"]},
            )
            self._send_json(HTTPStatus.OK, res)
            return

        if path == "/api/friends/respond":
            requester_id = str(body.get("requester_id", "")).strip()
            accept = bool(body.get("accept", False))
            res, err = self.server.db.respond_friend_request(user["id"], requester_id, accept)
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self.server.broker.publish(
                requester_id,
                "friend_update",
                {"user_id": user["id"], "driver_name": user["driver_name"], "accepted": accept},
            )
            self._send_json(HTTPStatus.OK, res)
            return

        if path == "/api/matchmaking/quick":
            res, err = self.server.db.quick_matchmaking(
                user_id=user["id"],
                udp_host=str(body.get("udp_host") or self._client_ip()),
            )
            if err or not res:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err or "Falha no matchmaking."})
                return
            room = res["room"]
            if res["action"] == "joined":
                self._post_system_chat(room, f"{user['driver_name']} entrou via Partida Rapida e ja esta Pronto!")
                self._notify_room_members(room, "room_update")
            elif res["action"] == "created":
                self._post_system_chat(room, f"Sala de Partida Rapida criada por {user['driver_name']}.")
                self.server.broker.publish_all(
                    "activity",
                    {"text": f"⚡ {user['driver_name']} abriu uma Partida Rapida em {room['track_name']}!"},
                )
            self._send_json(HTTPStatus.OK, res)
            return

        if path == "/api/rooms":
            room, err = self.server.db.create_room(
                host_id=user["id"],
                name=str(body.get("name", "Sala GT3 Online")),
                track_name=str(body.get("track_name", GT3_TRACKS[0])),
                laps=int(body.get("laps", 3)),
                max_players=int(body.get("max_players", 6)),
                is_private=bool(body.get("is_private", False)),
                udp_host=str(body.get("udp_host") or self._client_ip()),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._send_json(HTTPStatus.CREATED, {"room": room})
            return

        if path == "/api/rooms/join-code":
            room, err = self.server.db.join_room_by_code(
                code=str(body.get("code", "")),
                user_id=user["id"],
                udp_host=str(body.get("udp_host") or self._client_ip()),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._notify_room_members(room, "room_update")
            self._send_json(HTTPStatus.OK, {"room": room})
            return

        if path.startswith("/api/rooms/"):
            parts = path.strip("/").split("/")
            if len(parts) == 4:
                room_id, action = parts[2], parts[3]
                if action == "join":
                    room, err = self.server.db.join_room(
                        room_id, user["id"], udp_host=str(body.get("udp_host") or self._client_ip())
                    )
                    if err:
                        self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                        return
                    self._post_system_chat(room, f"{user['driver_name']} entrou na sala.")
                    self._notify_room_members(room, "room_update")
                    self._send_json(HTTPStatus.OK, {"room": room})
                    return

                if action == "leave":
                    before = self.server.db.get_room(room_id)
                    self.server.db.leave_room(room_id, user["id"])
                    after = self.server.db.get_room(room_id)
                    if after:
                        self._post_system_chat(after, f"{user['driver_name']} saiu da sala.")
                    if before:
                        ids = [m["user_id"] for m in before["members"] if m["user_id"] != user["id"]]
                        self.server.broker.publish_many(ids, "room_update", {"room_id": room_id, "room": after})
                    self._send_json(HTTPStatus.OK, {"left": True})
                    return

                if action == "ready":
                    is_ready = bool(body.get("ready", True))
                    room, err = self.server.db.set_room_ready(
                        room_id,
                        user["id"],
                        is_ready,
                        udp_host=body.get("udp_host"),
                        udp_port=body.get("udp_port"),
                    )
                    if err:
                        self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                        return
                    self._post_system_chat(
                        room,
                        f"{user['driver_name']} marcou {'PRONTO' if is_ready else 'AGUARDANDO'}.",
                    )
                    self._notify_room_members(room, "room_update")
                    self._send_json(HTTPStatus.OK, {"room": room})
                    return

                if action == "chat":
                    msg, err = self.server.db.add_room_message(
                        room_id=room_id,
                        user_id=user["id"],
                        sender_name=user["driver_name"],
                        message=str(body.get("message", "")),
                        is_system=False,
                    )
                    if err or not msg:
                        self._send_json(HTTPStatus.BAD_REQUEST, {"error": err or "Erro ao enviar mensagem."})
                        return
                    room = self.server.db.get_room(room_id)
                    if room:
                        self._notify_room_members(room, "chat_message", extra=msg)
                    self._send_json(HTTPStatus.CREATED, {"message": msg})
                    return

                if action == "start":
                    room, err = self.server.db.start_room_race(room_id, user["id"])
                    if err:
                        self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                        return
                    self._post_system_chat(room, f"🏁 Largada iniciada em {room['track_name']}! Contagem 3-2-1...")
                    self._notify_room_members(
                        room,
                        "race_countdown",
                        extra={"countdown_seconds": 3, "room_id": room_id, "track_name": room["track_name"]},
                    )
                    self._send_json(HTTPStatus.OK, {"room": room, "countdown_seconds": 3})
                    return

                if action == "finish":
                    res, err = self.server.db.finish_room_race(
                        room_id=room_id,
                        actor_user_id=user["id"],
                        standings=body.get("standings", []),
                        match_id=body.get("match_id"),
                    )
                    if err:
                        self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                        return
                    updated_room = self.server.db.get_room(room_id)
                    winner = res["payouts"][0] if res and res.get("payouts") else None
                    if winner:
                        self.server.broker.publish_all(
                            "activity",
                            {
                                "text": f"🏆 {winner['driver_name']} venceu em {res['track_name']} (+{winner['credits_awarded']:,} Cr.)!".replace(",", ".")
                            },
                        )
                    if updated_room:
                        self._post_system_chat(
                            updated_room,
                            f"Corrida concluida! Vencedor: {winner['driver_name']}." if winner else "Corrida concluida!",
                        )
                        self._notify_room_members(updated_room, "race_finished", extra=res)
                    self._send_json(HTTPStatus.OK, res)
                    return

        if path == "/api/invites":
            inv, err = self.server.db.send_invite(
                room_id=str(body.get("room_id", "")),
                from_user_id=user["id"],
                to_user_id=str(body.get("to_user_id", "")),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self.server.broker.publish(inv["to_user_id"], "invite", inv)
            self._send_json(HTTPStatus.CREATED, {"invite": inv})
            return

        if path.startswith("/api/invites/") and path.endswith("/respond"):
            invite_id = path.strip("/").split("/")[2]
            res, err = self.server.db.respond_invite(
                invite_id=invite_id,
                user_id=user["id"],
                accept=bool(body.get("accept", False)),
                udp_host=str(body.get("udp_host") or self._client_ip()),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            if res and res.get("room"):
                self._notify_room_members(res["room"], "room_update")
            self._send_json(HTTPStatus.OK, res)
            return

        if path == "/api/shop/buy":
            res, err = self.server.db.buy_car(
                user_id=user["id"],
                car_id=str(body.get("car_id", "")),
                custom_color=body.get("custom_color"),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self.server.broker.publish_all(
                "activity",
                {"text": f"🚗 {user['driver_name']} comprou {res['car']['name']}!"},
            )
            self._send_json(HTTPStatus.OK, res)
            return

        if path == "/api/garage/equip":
            updated, err = self.server.db.equip_car(user["id"], str(body.get("car_id", "")))
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._send_json(HTTPStatus.OK, {"user": updated})
            return

        if path == "/api/launcher/start":
            room_id = str(body.get("room_id", "")).strip()
            dry_run = bool(body.get("dry_run", False))
            gpu_scale = int(body.get("gpu_scale", 2))
            cfg, err = self.server.db.get_peer_config_for_member(room_id, user["id"])
            if err or not cfg:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err or "Sala invalida."})
                return
            resolved_peers = self._resolve_peers_for_client(cfg["peers"])
            if dry_run:
                spec = build_gt3_launch_spec(
                    local_udp_port=cfg["local_udp_port"],
                    peer_endpoints=resolved_peers,
                    room_code=cfg["room_code"],
                    user_id=user["id"],
                    gpu_scale=gpu_scale,
                )
                self._send_json(HTTPStatus.OK, {"dry_run": True, "spec": spec})
                return
            launch_res = launch_gt3_instance(
                local_udp_port=cfg["local_udp_port"],
                peer_endpoints=resolved_peers,
                room_code=cfg["room_code"],
                user_id=user["id"],
                gpu_scale=gpu_scale,
            )
            status = HTTPStatus.OK if launch_res.get("launched") else HTTPStatus.BAD_REQUEST
            self._send_json(status, launch_res)
            return

        if path == "/api/native/action":
            self._handle_native_action(user, body)
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Rota nao encontrada."})

    def do_PATCH(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query)
        body = self._read_json_body()
        user = self._require_user(query)
        if not user:
            return

        if path == "/api/profile":
            updated, err = self.server.db.update_profile(
                user["id"],
                driver_name=body.get("driver_name"),
                avatar=body.get("avatar"),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._send_json(HTTPStatus.OK, {"user": updated})
            return

        if path.startswith("/api/rooms/") and path.endswith("/settings"):
            room_id = path.strip("/").split("/")[2]
            room, err = self.server.db.update_room_settings(
                room_id=room_id,
                host_id=user["id"],
                track_name=body.get("track_name"),
                laps=body.get("laps"),
                is_private=body.get("is_private"),
                name=body.get("name"),
            )
            if err:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": err})
                return
            self._notify_room_members(room, "room_update")
            self._send_json(HTTPStatus.OK, {"room": room})
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Rota nao encontrada."})

    def do_DELETE(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query)
        user = self._require_user(query)
        if not user:
            return

        if path.startswith("/api/friends/"):
            target_id = path.split("/api/friends/", 1)[1].strip("/")
            removed = self.server.db.remove_friend(user["id"], target_id)
            if removed:
                self.server.broker.publish(target_id, "friend_update", {"removed_by": user["id"]})
            self._send_json(HTTPStatus.OK, {"removed": removed})
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Rota nao encontrada."})

    def _send_text(self, status: int, text: str) -> None:
        body = text.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    @staticmethod
    def _clean_field(val: Any) -> str:
        return str(val if val is not None else "").replace("|", "/").replace("\r", " ").replace("\n", " ")

    def _handle_native_auth(self, body: Dict[str, Any]) -> None:
        op = str(body.get("op", "guest"))
        if op == "guest":
            res, err = self.server.db.create_guest_user(client_ip=self._client_ip())
        elif op == "login":
            res, err = self.server.db.login_user(
                username=str(body.get("username", "")),
                password=str(body.get("password", "")),
                client_ip=self._client_ip(),
            )
        elif op == "register":
            res, err = self.server.db.register_user(
                username=str(body.get("username", "")),
                driver_name=str(body.get("driver_name", "")),
                password=str(body.get("password", "")),
                avatar="helmet_red",
                client_ip=self._client_ip(),
            )
        else:
            self._send_text(HTTPStatus.BAD_REQUEST, "ERR|Operacao invalida")
            return
        if err or not res:
            self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{self._clean_field(err or 'Falha na autenticacao')}")
            return
        u = res["user"]
        rec = res.get("recovery_code", "")
        self._send_text(
            HTTPStatus.OK,
            f"OK|{res['token']}|{self._clean_field(u['driver_name'])}|{self._clean_field(rec)}",
        )

    def _resolve_peers_for_client(self, peers: List[str]) -> List[str]:
        """Retorna o Relay UDP publico se configurado; senao resolve 127.0.0.1 para IP LAN/VPN."""
        public_relay = os.environ.get("GT3_PUBLIC_UDP_RELAY", "").strip()
        if public_relay:
            return [public_relay]
        client_ip = self._client_ip()
        if client_ip in ("127.0.0.1", "::1", "localhost"):
            return list(peers)
        try:
            server_ip = self.request.getsockname()[0]
        except OSError:
            server_ip = "127.0.0.1"
        resolved: List[str] = []
        for ep in peers:
            if ep.startswith("127.0.0.1:") and server_ip and server_ip != "127.0.0.1":
                resolved.append(f"{server_ip}:{ep.split(':', 1)[1]}")
            else:
                resolved.append(ep)
        return resolved

    def _handle_native_state(self, user: Dict[str, Any]) -> None:
        c = self._clean_field
        lines: List[str] = []
        uid = user["id"]
        lines.append(
            f"ME|{c(uid)}|{c(user['username'])}|{c(user['driver_name'])}|{user['credits']}|{user['level']}|{user['wins']}|{user['races']}|{c(user['equipped_car_name'])}|{c(user['equipped_car_id'])}"
        )
        fr = self.server.db.list_friends(uid)
        friends_online = sum(1 for f in fr["friends"] if f["online"])
        lines.append(
            f"ME_EXT|{c(user['avatar'])}|{c(user['division'])}|{user['skill_rating']}|{user['season_points']}|{user['podiums']}|{user['losses']}|{user['win_rate']}|{user['reputation']}|{user['play_time_seconds']}|{friends_online}"
        )
        for p in self.server.db.list_players(only_online=False)[:24]:
            lines.append(
                f"PLAYER|{c(p['id'])}|{c(p['driver_name'])}|{1 if p['online'] else 0}|{p['level']}|{p['wins']}|{p['races']}|{c(p['equipped_car_name'])}"
            )
        for f in fr["incoming_requests"]:
            lines.append(f"FRIEND|incoming|{c(f['id'])}|{c(f['driver_name'])}|{1 if f['online'] else 0}|{f['level']}|{c(f['equipped_car_name'])}")
        for f in fr["friends"]:
            lines.append(f"FRIEND|accepted|{c(f['id'])}|{c(f['driver_name'])}|{1 if f['online'] else 0}|{f['level']}|{c(f['equipped_car_name'])}")
        for f in fr["outgoing_requests"]:
            lines.append(f"FRIEND|outgoing|{c(f['id'])}|{c(f['driver_name'])}|{1 if f['online'] else 0}|{f['level']}|{c(f['equipped_car_name'])}")

        rooms = self.server.db.list_rooms(uid)
        my_room = None
        for r in rooms[:12]:
            is_mine = any(m["user_id"] == uid for m in r["members"])
            if is_mine:
                my_room = r
            lines.append(
                f"ROOM|{c(r['id'])}|{c(r['code'])}|{c(r['name'])}|{c(r['track_name'])}|{r['laps']}|{r['member_count']}|{r['max_players']}|{1 if r['is_private'] else 0}|{c(r['status'])}|{c(r['host_id'])}|{1 if is_mine else 0}"
            )
            lines.append(
                f"ROOM_EXT|{c(r['id'])}|{r['entry_fee']}|{r['prize_pool']}|{c(r['start_type'])}|{1 if r['collisions'] else 0}|{r['hp_limit']}|{c(r['penalty_mode'])}|{1 if r['allow_spectators'] else 0}|{1 if r['has_password'] else 0}|{r['payout_p1']}|{r['payout_p2']}|{r['payout_p3']}|{r['rematch_count']}"
            )
        if my_room:
            for m in my_room["members"]:
                lines.append(
                    f"MEMBER|{c(m['user_id'])}|{c(m['driver_name'])}|{1 if m['is_host'] else 0}|{1 if m['ready'] else 0}|{c(m['udp_host'])}|{m['udp_port']}|{c(m['car_name'])}"
                )
            for msg in self.server.db.list_room_messages(my_room["id"], limit=14):
                lines.append(f"CHAT|{1 if msg['is_system'] else 0}|{c(msg['sender_name'])}|{c(msg['message'])}")
            cfg, _ = self.server.db.get_peer_config_for_member(my_room["id"], uid)
            if cfg:
                resolved_peers = self._resolve_peers_for_client(cfg["peers"])
                local_port = 0 if os.environ.get("GT3_PUBLIC_UDP_RELAY", "").strip() else cfg["local_udp_port"]
                lines.append(f"ILINK|{local_port}|{','.join(resolved_peers)}")

        for inv in self.server.db.list_invites(uid)[:5]:
            lines.append(
                f"INVITE|{c(inv['id'])}|{c(inv['room_id'])}|{c(inv['from_driver_name'])}|{c(inv['room_name'])}|{c(inv['track_name'])}|{inv['laps']}"
            )
        for car in self.server.db.list_shop(uid):
            lines.append(
                f"SHOP|{c(car['id'])}|{c(car['name'])}|{c(car['category'])}|{c(car['drivetrain'])}|{car['hp']}|{car['price']}|{1 if car['owned'] else 0}"
            )
        for it in self.server.db.list_shop_items(uid):
            lines.append(
                f"SHOPITEM|{c(it['id'])}|{c(it['name'])}|{c(it['category'])}|{it['price']}|{c(it['desc'])}|{1 if it['owned'] else 0}"
            )
        for inv_it in self.server.db.list_inventory(uid):
            lines.append(
                f"INV|{c(inv_it['item_id'])}|{c(inv_it['name'])}|{c(inv_it['category'])}|{c(inv_it['desc'])}"
            )
        garage_list = self.server.db.list_garage(uid)
        allowed_codes: List[str] = []
        has_unmapped_owned_car = False
        for car in garage_list:
            lines.append(
                f"GARAGE|{c(car['car_id'])}|{c(car['name'])}|{c(car['category'])}|{car['hp']}|{1 if car['equipped'] else 0}"
            )
            meta = self.server.db._car_meta(car["car_id"])
            gt3_code = str(meta.get("gt3_car_code", "")).strip()
            if gt3_code:
                allowed_codes.append(gt3_code)
            else:
                has_unmapped_owned_car = True
        # Ativa trava estrita quando todos os carros da garagem possuem hash GT3 mapeado
        enforce_lock = 1 if (allowed_codes and not has_unmapped_owned_car) else 0
        lines.append(f"CARPOLICY|{enforce_lock}|{','.join(allowed_codes)}")
        for rk in self.server.db.get_rankings("wins")[:15]:
            lines.append(
                f"RANK|{rk['rank']}|{c(rk['driver_name'])}|{1 if rk['online'] else 0}|{rk['level']}|{rk['wins']}|{rk['races']}|{rk['credits']}|{c(rk['equipped_car_name'])}"
            )
        for rk in self.server.db.get_rankings("skill")[:15]:
            lines.append(
                f"RANK_SKILL|{rk['rank']}|{c(rk['driver_name'])}|{1 if rk['online'] else 0}|{rk['level']}|{rk['skill_rating']}|{c(rk['division'])}|{rk['wins']}|{rk['races']}|{rk['season_points']}"
            )
        for t in self.server.db.list_tournaments(uid)[:10]:
            lines.append(
                f"TOURN|{c(t['id'])}|{c(t['name'])}|{t['entry_fee']}|{t['prize_pool']}|{t['participant_count']}|{t['max_players']}|{c(t['status'])}|{t['current_round']}|{1 if t['joined'] else 0}|{c(','.join(t['tracks']))}"
            )
        for h in self.server.db.get_race_history(uid, limit=10):
            lines.append(
                f"HIST|{c(h['track_name'])}|{h['position']}|{c(h['car_name'])}|{h['credits_awarded']}|{h['xp_awarded']}"
            )
        for a in self.server.db.list_achievements(uid)[:12]:
            lines.append(f"ACHV|{c(a['code'])}|{c(a['title'])}")
        for pm in self.server.db.list_private_messages(uid, limit=10):
            lines.append(f"PM|{c(pm['from_driver_name'])}|{c(pm['to_driver_name'])}|{c(pm['message'])}")
        self._send_text(HTTPStatus.OK, "\n".join(lines) + "\n")

    def _handle_native_action(self, user: Dict[str, Any], body: Dict[str, Any]) -> None:
        op = str(body.get("op", ""))
        uid = user["id"]
        c = self._clean_field

        if op == "quick_match":
            res, err = self.server.db.quick_matchmaking(uid, udp_host=self._client_ip())
            if err or not res:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._notify_room_members(res["room"], "room_update")
            self._send_text(HTTPStatus.OK, f"OK|Partida Rapida: {c(res['room']['name'])}")
            return
        if op == "create_room":
            room, err = self.server.db.create_room(
                uid,
                name=str(body.get("name", f"Sala de {user['driver_name']}")),
                track_name=str(body.get("track_name", GT3_TRACKS[0])),
                laps=int(body.get("laps", 3)),
                max_players=int(body.get("max_players", 6)),
                is_private=bool(body.get("is_private", False)),
                udp_host=self._client_ip(),
                password=str(body.get("password", "")),
                allow_spectators=bool(body.get("allow_spectators", True)),
                start_type=str(body.get("start_type", "standing")),
                collisions=bool(body.get("collisions", True)),
                hp_limit=int(body.get("hp_limit", 0)),
                penalty_mode=str(body.get("penalty_mode", "light")),
                entry_fee=int(body.get("entry_fee", 0)),
                payout_p1=int(body.get("payout_p1", 60)),
                payout_p2=int(body.get("payout_p2", 25)),
                payout_p3=int(body.get("payout_p3", 15)),
            )
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            fee_txt = f" | Aposta Cr.{room['entry_fee']}" if room["entry_fee"] > 0 else ""
            self._send_text(HTTPStatus.OK, f"OK|Sala criada ({room['code']}){fee_txt}")
            return
        if op == "join_room":
            room, err = self.server.db.join_room(
                str(body.get("room_id", "")),
                uid,
                udp_host=self._client_ip(),
                password=str(body.get("password", "")),
                as_spectator=bool(body.get("as_spectator", False)),
            )
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._post_system_chat(room, f"{user['driver_name']} entrou na sala.")
            self._notify_room_members(room, "room_update")
            self._send_text(HTTPStatus.OK, f"OK|Entrou em {c(room['name'])}")
            return
        if op == "join_by_code":
            room, err = self.server.db.join_room_by_code(
                str(body.get("code", "")), uid, udp_host=self._client_ip()
            )
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._post_system_chat(room, f"{user['driver_name']} entrou por codigo.")
            self._notify_room_members(room, "room_update")
            self._send_text(HTTPStatus.OK, f"OK|Entrou em {c(room['name'])}")
            return
        if op == "rematch":
            room, err = self.server.db.rematch_room(str(body.get("room_id", "")), uid)
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._post_system_chat(room, f"Revanche #{room['rematch_count']} iniciada pelo anfitriao!")
            self._notify_room_members(room, "room_update")
            self._send_text(HTTPStatus.OK, f"OK|Revanche #{room['rematch_count']} pronta!")
            return
        if op == "leave_room":
            self.server.db.leave_room(str(body.get("room_id", "")), uid)
            self._send_text(HTTPStatus.OK, "OK|Saiu da sala")
            return
        if op == "toggle_ready":
            room, err = self.server.db.set_room_ready(str(body.get("room_id", "")), uid, bool(body.get("ready", True)))
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._notify_room_members(room, "room_update")
            self._send_text(HTTPStatus.OK, "OK|Status atualizado")
            return
        if op == "start_race":
            room, err = self.server.db.start_room_race(str(body.get("room_id", "")), uid)
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._post_system_chat(room, f"Largada 3-2-1 iniciada em {room['track_name']}!")
            self._notify_room_members(room, "race_countdown", extra={"countdown_seconds": 3, "room_id": room["id"]})
            self._send_text(HTTPStatus.OK, "OK|Corrida iniciada! Va em Batalha i.LINK")
            return
        if op == "start_bot_race":
            bot_count = int(body.get("bot_count", 5) or 5)
            room, err = self.server.db.start_bot_race(str(body.get("room_id", "")), uid, bot_count=bot_count)
            if err or not room:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._post_system_chat(
                room,
                f"Modo Solo vs {room.get('bot_count', bot_count)} Bots IA iniciado em {room['track_name']}! "
                "Corra em Corrida Unica (Single Race) no GT3 e aperte F10 ao terminar para receber premios!",
            )
            self._notify_room_members(room, "room_update")
            self._send_text(HTTPStatus.OK, f"OK|Corrida vs {room.get('bot_count', bot_count)} Bots iniciada! Va em Corrida Unica no GT3!")
            return
        if op == "finish_race":
            room = self.server.db.get_room(str(body.get("room_id", "")))
            if not room:
                self._send_text(HTTPStatus.BAD_REQUEST, "ERR|Sala nao encontrada")
                return
            standings = [{"user_id": m["user_id"], "position": idx + 1} for idx, m in enumerate(room["members"])]
            res, err = self.server.db.finish_room_race(room["id"], uid, standings)
            if err or not res:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._send_text(HTTPStatus.OK, "OK|Recompensas distribuidas!")
            return
        if op == "chat":
            msg, err = self.server.db.add_room_message(
                str(body.get("room_id", "")), uid, user["driver_name"], str(body.get("message", ""))
            )
            if err or not msg:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._send_text(HTTPStatus.OK, "OK|Mensagem enviada")
            return
        if op == "friend_request":
            _, err = self.server.db.send_friend_request(uid, str(body.get("target_id", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Pedido enviado!")
            return
        if op == "friend_respond":
            _, err = self.server.db.respond_friend_request(uid, str(body.get("target_id", "")), bool(body.get("accept", True)))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Amizade atualizada!")
            return
        if op == "friend_remove":
            self.server.db.remove_friend(uid, str(body.get("target_id", "")))
            self._send_text(HTTPStatus.OK, "OK|Amigo removido")
            return
        if op == "invite":
            inv, err = self.server.db.send_invite(str(body.get("room_id", "")), uid, str(body.get("target_id", "")))
            if err or not inv:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self.server.broker.publish(inv["to_user_id"], "invite", inv)
            self._send_text(HTTPStatus.OK, "OK|Convite enviado!")
            return
        if op == "invite_respond":
            res, err = self.server.db.respond_invite(
                str(body.get("invite_id", "")), uid, bool(body.get("accept", True)), udp_host=self._client_ip()
            )
            if err or not res:
                self._send_text(HTTPStatus.BAD_REQUEST, f"ERR|{c(err)}")
                return
            self._send_text(HTTPStatus.OK, "OK|Entrou na sala!" if body.get("accept", True) else "OK|Convite recusado")
            return
        if op == "buy_car":
            res, err = self.server.db.buy_car(uid, str(body.get("car_id", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else f"OK|Comprou {c(res['car']['name'])}!")
            return
        if op == "buy_item":
            res, err = self.server.db.buy_shop_item(uid, str(body.get("item_id", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else f"OK|Comprou {c(res['item']['name'])}!")
            return
        if op == "equip_car":
            _, err = self.server.db.equip_car(uid, str(body.get("car_id", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Carro equipado!")
            return
        if op == "block_user":
            _, err = self.server.db.block_user(uid, str(body.get("target_id", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Jogador bloqueado")
            return
        if op == "report_user":
            _, err = self.server.db.report_user(uid, str(body.get("target_id", "")), str(body.get("reason", "Conduta antidesportiva")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Denuncia registrada")
            return
        if op == "send_pm":
            _, err = self.server.db.send_private_message(uid, str(body.get("target_id", "")), str(body.get("message", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Mensagem privada enviada!")
            return
        if op == "create_tournament":
            t, err = self.server.db.create_tournament(
                uid,
                name=str(body.get("name", f"Copa de {user['driver_name']}")),
                entry_fee=int(body.get("entry_fee", 2000)),
            )
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else f"OK|Campeonato criado: {c(t['name'])}")
            return
        if op == "join_tournament":
            t, err = self.server.db.join_tournament(uid, str(body.get("tournament_id", "")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else f"OK|Inscrito em {c(t['name'])}!")
            return
        if op == "set_avatar":
            _, err = self.server.db.update_avatar(uid, str(body.get("avatar", "helmet_red")))
            self._send_text(HTTPStatus.BAD_REQUEST if err else HTTPStatus.OK, f"ERR|{c(err)}" if err else "OK|Avatar atualizado!")
            return
        self._send_text(HTTPStatus.BAD_REQUEST, "ERR|Acao desconhecida")

    def _post_system_chat(self, room: Optional[Dict[str, Any]], text: str) -> None:
        if not room:
            return
        msg, _ = self.server.db.add_room_message(
            room_id=room["id"],
            user_id=None,
            sender_name="Sistema",
            message=text,
            is_system=True,
        )
        if msg:
            self._notify_room_members(room, "chat_message", extra=msg)

    def _notify_room_members(
        self, room: Optional[Dict[str, Any]], event_type: str, extra: Optional[Dict[str, Any]] = None
    ) -> None:
        if not room:
            return
        ids = [m["user_id"] for m in room.get("members", [])]
        payload: Dict[str, Any] = {"room": room}
        if extra:
            payload["details"] = extra
        self.server.broker.publish_many(ids, event_type, payload)


def run_server(
    host: str = DEFAULT_HOST,
    port: int = DEFAULT_PORT,
    db_path: Path = DEFAULT_DB_PATH,
    open_browser: bool = False,
    udp_relay_port: int = 0,
    udp_bind_host: str = "",
) -> None:
    srv = GT3OnlineServer((host, port), db_path=db_path)
    actual_port = srv.server_address[1]
    relay: Optional[UDPRelayServer] = None
    if udp_relay_port > 0:
        bind_udp = (udp_bind_host or os.environ.get("GT3_UDP_BIND_HOST", "") or host).strip()
        try:
            relay = UDPRelayServer(host=bind_udp, port=udp_relay_port)
            relay.start()
            print(f"[GT3-ONLINE] Relay UDP i.Link ativo em {bind_udp}:{relay.bound_port} (sem VPN!)")
        except OSError as exc:
            print(f"[GT3-ONLINE] Aviso: Relay UDP {bind_udp}:{udp_relay_port} indisponivel ({exc}).")
    url = f"http://127.0.0.1:{actual_port}/"
    print(f"[GT3-ONLINE] Hub Online ativo em {url} (escutando {host}:{actual_port})")
    print(f"[GT3-ONLINE] Banco de dados: {db_path}")
    if open_browser:
        threading.Timer(0.6, lambda: webbrowser.open(url)).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\n[GT3-ONLINE] Encerrando servidor...")
    finally:
        if relay:
            relay.stop()
        srv.server_close()


def main() -> None:
    parser = argparse.ArgumentParser(description="Servidor Hub Online do Gran Turismo 3 Recompilado")
    parser.add_argument("--host", default=DEFAULT_HOST)
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--udp-relay-port", type=int, default=0, help="Porta UDP do Relay publico (ex: 13950)")
    parser.add_argument("--udp-host", default="", help="Host de bind do Relay UDP (ex: fly-global-services no Fly.io)")
    parser.add_argument("--db", default=str(DEFAULT_DB_PATH))
    parser.add_argument("--open-browser", action="store_true")
    args = parser.parse_args()
    run_server(
        host=args.host,
        port=args.port,
        db_path=Path(args.db),
        open_browser=args.open_browser,
        udp_relay_port=args.udp_relay_port,
        udp_bind_host=args.udp_host,
    )


if __name__ == "__main__":
    main()
