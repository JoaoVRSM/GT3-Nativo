"""Agente local leve (127.0.0.1:8766) para abrir o GT3 automaticamente no PC do cliente remoto."""

from __future__ import annotations

import argparse
import json
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any

from .launcher_bridge import launch_gt3_instance


class LocalAgentHandler(BaseHTTPRequestHandler):
    def log_message(self, format: str, *args: Any) -> None:
        return

    def _send_cors_headers(self) -> None:
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def _send_json(self, status: int, payload: Any) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self._send_cors_headers()
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_OPTIONS(self) -> None:
        self.send_response(HTTPStatus.NO_CONTENT)
        self._send_cors_headers()
        self.end_headers()

    def do_GET(self) -> None:
        if self.path == "/health":
            self._send_json(HTTPStatus.OK, {"ok": True, "agent": "gt3_local_launcher"})
            return
        self._send_json(HTTPStatus.NOT_FOUND, {"error": "Rota nao encontrada."})

    def do_POST(self) -> None:
        if self.path != "/launch":
            self._send_json(HTTPStatus.NOT_FOUND, {"error": "Rota nao encontrada."})
            return
        length = int(self.headers.get("Content-Length", "0") or "0")
        raw = self.rfile.read(min(length, 65536)) if length > 0 else b"{}"
        try:
            body = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            body = {}
        res = launch_gt3_instance(
            local_udp_port=int(body.get("local_udp_port", 13940)),
            peer_endpoints=list(body.get("peers", [])),
            room_code=str(body.get("room_code", "ROOM")),
            user_id=str(body.get("user_id", "local")),
            gpu_scale=int(body.get("gpu_scale", 2)),
        )
        self._send_json(HTTPStatus.OK if res.get("launched") else HTTPStatus.BAD_REQUEST, res)


def main() -> None:
    parser = argparse.ArgumentParser(description="Agente Local de Lancamento Automatico do GT3")
    parser.add_argument("--port", type=int, default=8766)
    args = parser.parse_args()
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), LocalAgentHandler)
    srv.daemon_threads = True
    print(f"[GT3-AGENT] Agente local ativo em http://127.0.0.1:{args.port} (pronto para auto-abrir o GT3)")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
