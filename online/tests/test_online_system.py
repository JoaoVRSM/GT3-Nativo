"""Testes automatizados ponta a ponta do Sistema Online do GT3 Recompilado."""

from __future__ import annotations

import json
import sqlite3
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any, Dict, Optional, Tuple

from online.server import GT3OnlineServer, UDPRelayServer


class GT3OnlineSystemTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.db_path = Path(self._tmp.name) / "test_gt3_online.db"
        self._start_server()

    def tearDown(self) -> None:
        self._stop_server()
        self._tmp.cleanup()

    def _start_server(self) -> None:
        self.server = GT3OnlineServer(("127.0.0.1", 0), db_path=self.db_path)
        self.port = self.server.server_address[1]
        self.base_url = f"http://127.0.0.1:{self.port}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def _stop_server(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=3.0)

    def _req(
        self,
        method: str,
        path: str,
        body: Optional[Dict[str, Any]] = None,
        token: Optional[str] = None,
    ) -> Tuple[int, Dict[str, Any]]:
        data = json.dumps(body).encode("utf-8") if body is not None else None
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = f"Bearer {token}"
        req = urllib.request.Request(f"{self.base_url}{path}", data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=5) as resp:
                return resp.status, json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as exc:
            raw = exc.read().decode("utf-8")
            return exc.code, json.loads(raw) if raw else {}

    def _register(self, username: str, driver: str, password: str = "senha123") -> Dict[str, Any]:
        status, res = self._req(
            "POST",
            "/api/auth/register",
            {"username": username, "driver_name": driver, "password": password, "avatar": "helmet_blue"},
        )
        self.assertEqual(status, 201, f"Falha ao registrar {username}: {res}")
        return res

    def test_accounts_hashing_recovery_and_persistence(self) -> None:
        reg = self._register("senna_br", "Ayrton", "turbo123")
        token = reg["token"]
        recovery = reg["recovery_code"]
        self.assertTrue(recovery.startswith("GT3-"))
        self.assertEqual(reg["user"]["credits"], 18000)

        # Verifica que a senha NAO foi salva em texto puro no SQLite
        conn = sqlite3.connect(str(self.db_path))
        stored_hash = conn.execute(
            "SELECT password_hash FROM users WHERE username = 'senna_br'"
        ).fetchone()[0]
        conn.close()
        self.assertTrue(stored_hash.startswith("scrypt$"))
        self.assertNotIn("turbo123", stored_hash)

        # Logout invalida sessao
        st, _ = self._req("POST", "/api/auth/logout", token=token)
        self.assertEqual(st, 200)
        st, _ = self._req("GET", "/api/profile", token=token)
        self.assertEqual(st, 401)

        # Recuperacao de senha funciona e gera novo codigo
        st, rec = self._req(
            "POST",
            "/api/auth/recover",
            {"username": "senna_br", "recovery_code": recovery, "new_password": "nova_senha_99"},
        )
        self.assertEqual(st, 200)
        self.assertTrue(rec["recovered"])
        self.assertNotEqual(rec["new_recovery_code"], recovery)

        # Reinicia o servidor para provar persistencia apos fechar
        self._stop_server()
        self._start_server()

        st, login = self._req("POST", "/api/auth/login", {"username": "senna_br", "password": "nova_senha_99"})
        self.assertEqual(st, 200)
        self.assertEqual(login["user"]["driver_name"], "Ayrton")
        self.assertEqual(login["user"]["credits"], 18000)

    def test_online_players_friends_and_profiles(self) -> None:
        p1 = self._register("piloto1", "Piloto Um")
        p2 = self._register("piloto2", "Piloto Dois")

        st, online = self._req("GET", "/api/players/online?only_online=1", token=p1["token"])
        self.assertEqual(st, 200)
        self.assertEqual(len(online["players"]), 2)

        # Envia e aceita solicitacao de amizade
        st, _ = self._req(
            "POST",
            "/api/friends/request",
            {"target_user_id": p2["user"]["id"]},
            token=p1["token"],
        )
        self.assertEqual(st, 200)

        st, p2_friends = self._req("GET", "/api/friends", token=p2["token"])
        self.assertEqual(st, 200)
        self.assertEqual(len(p2_friends["incoming_requests"]), 1)

        st, _ = self._req(
            "POST",
            "/api/friends/respond",
            {"requester_id": p1["user"]["id"], "accept": True},
            token=p2["token"],
        )
        self.assertEqual(st, 200)

        st, p1_friends = self._req("GET", "/api/friends", token=p1["token"])
        self.assertEqual(len(p1_friends["friends"]), 1)
        self.assertEqual(p1_friends["friends"][0]["id"], p2["user"]["id"])

        # Perfil publico
        st, prof = self._req("GET", f"/api/players/{p2['user']['id']}", token=p1["token"])
        self.assertEqual(st, 200)
        self.assertEqual(prof["player"]["driver_name"], "Piloto Dois")

        # Remover amigo
        st, rem = self._req("DELETE", f"/api/friends/{p2['user']['id']}", token=p1["token"])
        self.assertEqual(st, 200)
        self.assertTrue(rem["removed"])

    def test_rooms_invites_ilink_launch_and_reward_table(self) -> None:
        users = [self._register(f"racer{i}", f"Corredor {i}") for i in range(1, 6)]
        host = users[0]

        # Cria sala privada
        st, created = self._req(
            "POST",
            "/api/rooms",
            {
                "name": "Copa Trial Mountain",
                "track_name": "Trial Mountain",
                "laps": 5,
                "max_players": 6,
                "is_private": True,
                "udp_host": "127.0.0.1",
            },
            token=host["token"],
        )
        self.assertEqual(st, 201)
        room = created["room"]
        room_id = room["id"]

        # Jogador sem convite nao pode entrar na sala privada
        st, _ = self._req("POST", f"/api/rooms/{room_id}/join", {}, token=users[1]["token"])
        self.assertEqual(st, 400)

        # Host convida os demais 4 jogadores e todos aceitam + marcam pronto
        for guest in users[1:]:
            st, inv_res = self._req(
                "POST",
                "/api/invites",
                {"room_id": room_id, "to_user_id": guest["user"]["id"]},
                token=host["token"],
            )
            self.assertEqual(st, 201)
            inv_id = inv_res["invite"]["id"]

            st, inv_list = self._req("GET", "/api/invites", token=guest["token"])
            self.assertEqual(st, 200)
            self.assertEqual(len(inv_list["invites"]), 1)

            st, resp = self._req(
                "POST",
                f"/api/invites/{inv_id}/respond",
                {"accept": True, "udp_host": "127.0.0.1"},
                token=guest["token"],
            )
            self.assertEqual(st, 200)
            self.assertEqual(resp["status"], "accepted")

            st, _ = self._req(
                "POST",
                f"/api/rooms/{room_id}/ready",
                {"ready": True},
                token=guest["token"],
            )
            self.assertEqual(st, 200)

        # Host inicia a corrida
        st, started = self._req("POST", f"/api/rooms/{room_id}/start", {}, token=host["token"])
        self.assertEqual(st, 200)
        self.assertEqual(started["room"]["status"], "racing")

        # Verifica configuracao exata da ponte i.Link UDP existente (dry_run)
        st, launch = self._req(
            "POST",
            "/api/launcher/start",
            {"room_id": room_id, "dry_run": True},
            token=host["token"],
        )
        self.assertEqual(st, 200)
        env = launch["spec"]["env"]
        self.assertEqual(env["PS2_ILINK_NET"], "1")
        self.assertEqual(env["PS2_ILINK_PORT"], "13940")
        self.assertEqual(len(env["PS2_ILINK_PEERS"].split(",")), 4)

        # Finaliza corrida e verifica tabela de recompensas: 10k, 7k, 5k, 3k, 1k
        standings = [
            {"user_id": users[i]["user"]["id"], "position": i + 1}
            for i in range(5)
        ]
        st, finished = self._req(
            "POST",
            f"/api/rooms/{room_id}/finish",
            {"standings": standings, "match_id": "match-001"},
            token=host["token"],
        )
        self.assertEqual(st, 200)
        payouts = [p["credits_awarded"] for p in finished["payouts"]]
        self.assertEqual(payouts, [10000, 7000, 5000, 3000, 1000])

        # Protecao contra duplicidade de match_id
        st, _ = self._req(
            "POST",
            f"/api/rooms/{room_id}/finish",
            {"standings": standings, "match_id": "match-001"},
            token=host["token"],
        )
        self.assertEqual(st, 400)

        # Host agora tem 18000 + 10000 = 28000 Cr. -> compra Nissan Silvia S15 (25600 Cr.) e equipa
        st, buy = self._req(
            "POST",
            "/api/shop/buy",
            {"car_id": "nissan_silvia_s15"},
            token=host["token"],
        )
        self.assertEqual(st, 200)
        self.assertEqual(buy["credits"], 2400)

        st, eq = self._req(
            "POST",
            "/api/garage/equip",
            {"car_id": "nissan_silvia_s15"},
            token=host["token"],
        )
        self.assertEqual(st, 200)
        self.assertEqual(eq["user"]["equipped_car_id"], "nissan_silvia_s15")

        # Ranking coloca host em #1 com 1 vitoria
        st, rank = self._req("GET", "/api/rankings?sort=wins", token=host["token"])
        self.assertEqual(st, 200)
        self.assertEqual(rank["rankings"][0]["id"], host["user"]["id"])
        self.assertEqual(rank["rankings"][0]["wins"], 1)

    def test_quick_matchmaking_live_chat_and_countdown(self) -> None:
        p1 = self._register("quick1", "Piloto Rapido 1")
        p2 = self._register("quick2", "Piloto Rapido 2")

        # 1º jogador aciona Partida Rapida -> cria sala publica automaticamente
        st, q1 = self._req("POST", "/api/matchmaking/quick", {"udp_host": "127.0.0.1"}, token=p1["token"])
        self.assertEqual(st, 200)
        self.assertEqual(q1["action"], "created")
        room_id = q1["room"]["id"]

        # 2º jogador aciona Partida Rapida -> entra automaticamente na sala aberta e marca Pronto
        st, q2 = self._req("POST", "/api/matchmaking/quick", {"udp_host": "127.0.0.1"}, token=p2["token"])
        self.assertEqual(st, 200)
        self.assertEqual(q2["action"], "joined")
        self.assertEqual(q2["room"]["id"], room_id)
        p2_member = next(m for m in q2["room"]["members"] if m["user_id"] == p2["user"]["id"])
        self.assertTrue(p2_member["ready"])

        # Chat ao vivo da sala
        st, sent = self._req(
            "POST",
            f"/api/rooms/{room_id}/chat",
            {"message": "Bora Trial Mountain!"},
            token=p2["token"],
        )
        self.assertEqual(st, 201)
        self.assertEqual(sent["message"]["message"], "Bora Trial Mountain!")

        st, hist = self._req("GET", f"/api/rooms/{room_id}/chat", token=p1["token"])
        self.assertEqual(st, 200)
        texts = [m["message"] for m in hist["messages"]]
        self.assertIn("Bora Trial Mountain!", texts)

        # Host inicia contagem regressiva 3-2-1
        st, started = self._req("POST", f"/api/rooms/{room_id}/start", {}, token=p1["token"])
        self.assertEqual(st, 200)
        self.assertEqual(started["countdown_seconds"], 3)
        self.assertEqual(started["room"]["status"], "racing")

    def test_guest_instant_login(self) -> None:
        st, g1 = self._req("POST", "/api/auth/guest", {})
        self.assertEqual(st, 201)
        self.assertTrue(g1["is_guest"])
        self.assertEqual(g1["user"]["credits"], 18000)

        st, prof = self._req("GET", "/api/profile", token=g1["token"])
        self.assertEqual(st, 200)
        self.assertEqual(prof["user"]["id"], g1["user"]["id"])

    def test_native_overlay_wire_protocol(self) -> None:
        # 1. Guest login via /api/native/auth
        req = urllib.request.Request(
            f"{self.base_url}/api/native/auth",
            data=json.dumps({"op": "guest"}).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as resp:
            self.assertEqual(resp.status, 200)
            auth_line = resp.read().decode("utf-8").strip()
        parts = auth_line.split("|")
        self.assertEqual(parts[0], "OK")
        token = parts[1]

        # 2. Quick match via /api/native/action
        req2 = urllib.request.Request(
            f"{self.base_url}/api/native/action",
            data=json.dumps({"op": "quick_match"}).encode("utf-8"),
            headers={"Content-Type": "application/json", "Authorization": f"Bearer {token}"},
            method="POST",
        )
        with urllib.request.urlopen(req2, timeout=5) as resp2:
            self.assertEqual(resp2.status, 200)
            self.assertTrue(resp2.read().decode("utf-8").startswith("OK|"))

        # 3. Fetch full state via /api/native/state
        req3 = urllib.request.Request(
            f"{self.base_url}/api/native/state",
            headers={"Authorization": f"Bearer {token}"},
            method="GET",
        )
        with urllib.request.urlopen(req3, timeout=5) as resp3:
            self.assertEqual(resp3.status, 200)
            body = resp3.read().decode("utf-8")
        self.assertIn("ME|", body)
        self.assertIn("ROOM|", body)
        self.assertIn("SHOP|", body)
        self.assertIn("GARAGE|", body)
        self.assertIn("ILINK|13940|", body)
        self.assertIn("CARPOLICY|1|0xe5bf95836856cae4", body)

    def test_udp_relay_forwards_gt3_packets_without_vpn(self) -> None:
        import socket

        relay = UDPRelayServer("127.0.0.1", 0)
        relay.start()
        try:
            s1 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s1.settimeout(2.0)
            s2.settimeout(2.0)
            s1.bind(("127.0.0.1", 0))
            s2.bind(("127.0.0.1", 0))

            # Ambos mandam GT3H de saida para o Relay (como atras de NAT/CGNAT)
            pkt1 = b"GT3H" + b"\x01\x00\x08\x00" + (0x1111).to_bytes(8, "little")
            pkt2 = b"GT3H" + b"\x01\x00\x08\x00" + (0x2222).to_bytes(8, "little")
            s1.sendto(pkt1, ("127.0.0.1", relay.bound_port))
            s2.sendto(pkt2, ("127.0.0.1", relay.bound_port))

            # s1 recebe o pacote de s2 via Relay!
            rx1, _ = s1.recvfrom(2048)
            self.assertEqual(rx1, pkt2)

            # s1 manda frame GT3F e s2 recebe via Relay!
            frame_pkt = b"GT3F" + b"\x02\x00\x08\x00" + (0x1111).to_bytes(8, "little")
            s1.sendto(frame_pkt, ("127.0.0.1", relay.bound_port))
            rx2, _ = s2.recvfrom(2048)
            self.assertEqual(rx2, frame_pkt)
            s1.close()
            s2.close()
        finally:
            relay.stop()

    def test_static_web_hub_served(self) -> None:
        for path in ("/", "/styles.css", "/app.js"):
            with urllib.request.urlopen(f"{self.base_url}{path}", timeout=5) as resp:
                self.assertEqual(resp.status, 200)
                self.assertGreater(len(resp.read()), 100)

    def test_betting_reserve_refund_and_60_25_15_payout(self) -> None:
        p1 = self._register("bet_p1", "BetOne")
        p2 = self._register("bet_p2", "BetTwo")
        p3 = self._register("bet_p3", "BetThree")
        db = self.server.db

        # Host cria sala com aposta de 5.000 Cr. -> reserva imediata
        room, err = db.create_room(p1["user"]["id"], "Sala Apostada", entry_fee=5000, payout_p1=60, payout_p2=25, payout_p3=15)
        self.assertIsNone(err)
        self.assertEqual(room["prize_pool"], 5000)
        self.assertEqual(db.get_user_by_id(p1["user"]["id"])["credits"], 13000)

        # P2 entra e confirma -> reserva 5.000 Cr., depois cancela -> reembolso imediato!
        room, err = db.join_room(room["id"], p2["user"]["id"])
        self.assertIsNone(err)
        room, err = db.set_room_ready(room["id"], p2["user"]["id"], True)
        self.assertIsNone(err)
        self.assertEqual(room["prize_pool"], 10000)
        self.assertEqual(db.get_user_by_id(p2["user"]["id"])["credits"], 13000)

        room, err = db.set_room_ready(room["id"], p2["user"]["id"], False)
        self.assertIsNone(err)
        self.assertEqual(room["prize_pool"], 5000)
        self.assertEqual(db.get_user_by_id(p2["user"]["id"])["credits"], 18000)

        # P2 e P3 confirmam -> Pote total = 15.000 Cr. (60%=9000, 25%=3750, 15%=2250)
        room, _ = db.set_room_ready(room["id"], p2["user"]["id"], True)
        room, _ = db.join_room(room["id"], p3["user"]["id"])
        room, _ = db.set_room_ready(room["id"], p3["user"]["id"], True)
        self.assertEqual(room["prize_pool"], 15000)

        res, err = db.finish_room_race(
            room["id"],
            p1["user"]["id"],
            [
                {"user_id": p1["user"]["id"], "position": 1},
                {"user_id": p2["user"]["id"], "position": 2},
                {"user_id": p3["user"]["id"], "position": 3},
            ],
            match_id="bet-match-1",
        )
        self.assertIsNone(err)
        self.assertEqual(res["prize_pool_distributed"], 15000)
        # 1o: 13000 + 10000(base) + 9000(60%) = 32000
        self.assertEqual(db.get_user_by_id(p1["user"]["id"])["credits"], 32000)
        # 2o: 13000 + 7000(base) + 3750(25%) = 23750
        self.assertEqual(db.get_user_by_id(p2["user"]["id"])["credits"], 23750)
        # 3o: 13000 + 5000(base) + 2250(15%) = 20250
        self.assertEqual(db.get_user_by_id(p3["user"]["id"])["credits"], 20250)

        # Protecao contra pagamento duplicado
        dup, dup_err = db.finish_room_race(
            room["id"], p1["user"]["id"], [{"user_id": p1["user"]["id"], "position": 1}], match_id="bet-match-1"
        )
        self.assertIsNone(dup)
        self.assertIsNotNone(dup_err)

        # Verifica transacoes e conquistas registradas
        txs = db.list_transactions(p1["user"]["id"])
        self.assertGreaterEqual(len(txs), 2)
        achvs = {a["code"] for a in db.list_achievements(p1["user"]["id"])}
        self.assertIn("first_win", achvs)
        self.assertIn("high_roller", achvs)

    def test_advanced_rooms_password_hp_spectator_and_rematch(self) -> None:
        host = self._register("adv_host", "AdvHost")
        guest = self._register("adv_guest", "AdvGuest")
        db = self.server.db

        room, err = db.create_room(
            host["user"]["id"],
            "Sala Protegida",
            track_name="Tokyo R246",
            laps=5,
            password="gt3",
            hp_limit=160,
            start_type="rolling",
            collisions=False,
            allow_spectators=True,
        )
        self.assertIsNone(err)
        self.assertTrue(room["has_password"])
        self.assertEqual(room["start_type"], "rolling")
        self.assertFalse(room["collisions"])

        # Senha incorreta bloqueia
        _, bad_pw = db.join_room(room["id"], guest["user"]["id"], password="errada")
        self.assertIsNotNone(bad_pw)

        # Senha correta como espectador funciona
        room2, err = db.join_room(room["id"], guest["user"]["id"], password="gt3", as_spectator=True)
        self.assertIsNone(err)
        spec_member = [m for m in room2["members"] if m["user_id"] == guest["user"]["id"]][0]
        self.assertTrue(spec_member["is_spectator"])

        # Revanche incrementa rematch_count
        rem, err = db.rematch_room(room["id"], host["user"]["id"])
        self.assertIsNone(err)
        self.assertEqual(rem["rematch_count"], 1)

    def test_shop_items_inventory_social_block_dm_and_report(self) -> None:
        u1 = self._register("soc_u1", "AlphaPilot")
        u2 = self._register("soc_u2", "BetaPilot")
        db = self.server.db

        # Compra de peca/roda e verificacao de inventario + anti-duplicacao
        res, err = db.buy_shop_item(u1["user"]["id"], "part_turbo_st1")
        self.assertIsNone(err)
        self.assertTrue(res["bought"])
        _, dup_err = db.buy_shop_item(u1["user"]["id"], "part_turbo_st1")
        self.assertIsNotNone(dup_err)
        inv = db.list_inventory(u1["user"]["id"])
        self.assertEqual(len(inv), 1)
        self.assertEqual(inv[0]["item_id"], "part_turbo_st1")

        # Busca por nickname
        found = db.search_players("Beta")
        self.assertTrue(any(p["id"] == u2["user"]["id"] for p in found))

        # Chat privado (DM)
        pm, err = db.send_private_message(u1["user"]["id"], u2["user"]["id"], "Bora correr em Tokyo!")
        self.assertIsNone(err)
        self.assertEqual(pm["message"], "Bora correr em Tokyo!")
        msgs = db.list_private_messages(u2["user"]["id"], u1["user"]["id"])
        self.assertEqual(len(msgs), 1)

        # Bloquear impede novas DMs
        ok, err = db.block_user(u2["user"]["id"], u1["user"]["id"])
        self.assertTrue(ok)
        _, blocked_err = db.send_private_message(u1["user"]["id"], u2["user"]["id"], "Oi")
        self.assertIsNotNone(blocked_err)

        # Denuncia reduz reputacao
        ok, err = db.report_user(u1["user"]["id"], u2["user"]["id"], "Bateu de proposito")
        self.assertTrue(ok)
        self.assertEqual(db.get_user_by_id(u2["user"]["id"])["reputation"], 95)

    def test_tournaments_elo_divisions_and_history(self) -> None:
        u1 = self._register("tourn_u1", "ChampOne")
        db = self.server.db

        # Campeonatos oficiais semeados automaticamente
        tourns = db.list_tournaments(u1["user"]["id"])
        self.assertGreaterEqual(len(tourns), 2)
        t_id = tourns[0]["id"]
        joined_t, err = db.join_tournament(u1["user"]["id"], t_id)
        self.assertIsNone(err)
        self.assertTrue(joined_t["joined"])

        # Criar campeonato customizado
        custom_t, err = db.create_tournament(u1["user"]["id"], "Copa Personalizada", entry_fee=1000)
        self.assertIsNone(err)
        self.assertEqual(custom_t["name"], "Copa Personalizada")

        # Ranking por habilidade (ELO + divisao)
        skill_ranks = db.get_rankings("skill")
        self.assertTrue(any(r["division"] == "Bronze" and r["skill_rating"] >= 1000 for r in skill_ranks))

    def test_concurrent_room_joins_and_bets(self) -> None:
        import threading

        host = self._register("conc_host", "ConcHost")
        players = [self._register(f"conc_p{i}", f"ConcP{i}") for i in range(4)]
        db = self.server.db
        room, err = db.create_room(host["user"]["id"], "Sala Concorrente", max_players=6, entry_fee=1000)
        self.assertIsNone(err)

        errors = []

        def worker(uid: str) -> None:
            r, e = db.join_room(room["id"], uid)
            if e:
                errors.append(e)
                return
            _, e2 = db.set_room_ready(r["id"], uid, True)
            if e2:
                errors.append(e2)

        threads = [threading.Thread(target=worker, args=(p["user"]["id"],)) for p in players]
        for t in threads:
            t.start()
        for t in threads:
            t.join()

        self.assertEqual(errors, [])
        final_room = db.get_room(room["id"])
        self.assertEqual(final_room["member_count"], 5)
        self.assertEqual(final_room["prize_pool"], 5000)

    def test_solo_bot_race_and_rewards(self) -> None:
        db = self.server.db
        host, _ = db.register_user("solo_bot_driver", "SoloBot", "senha123")
        hid = host["user"]["id"]
        room, err = db.create_room(hid, name="Treino vs Bots", track_name="Trial Mountain", laps=3)
        self.assertIsNone(err)

        started, err2 = db.start_bot_race(room["id"], hid, bot_count=5)
        self.assertIsNone(err2)
        self.assertEqual(started["status"], "racing")
        self.assertEqual(started["bot_count"], 5)

        fin, err3 = db.finish_room_race(room["id"], hid, [{"user_id": hid, "position": 1}])
        self.assertIsNone(err3)
        self.assertIsNotNone(fin)
        after = db.get_user_by_id(hid)
        self.assertGreater(after["credits"], host["user"]["credits"])
        self.assertEqual(after["wins"], 1)


if __name__ == "__main__":
    unittest.main()
