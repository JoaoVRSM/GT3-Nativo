(() => {
  const state = {
    token: sessionStorage.getItem("gt3_online_token") || localStorage.getItem("gt3_online_token") || "",
    isGuest: Boolean(sessionStorage.getItem("gt3_online_token")),
    user: null,
    meta: { avatars: [], tracks: [], rewards: {} },
    activeTab: "players",
    players: [],
    friends: { friends: [], incoming_requests: [], outgoing_requests: [] },
    rooms: [],
    activeRoomId: null,
    roomChat: [],
    invites: [],
    shop: [],
    garage: [],
    rankings: [],
    soundEnabled: localStorage.getItem("gt3_sound_enabled") !== "0",
    autoLaunch: localStorage.getItem("gt3_auto_launch") !== "0",
    countdownActive: false,
    sse: null,
    pollTimer: null,
  };

  // Sintetizador leve de efeitos sonoros (Web Audio API, sem arquivos externos)
  const SoundFX = (() => {
    let ctx = null;
    function getCtx() {
      if (!state.soundEnabled) return null;
      const AC = window.AudioContext || window.webkitAudioContext;
      if (!AC) return null;
      if (!ctx) ctx = new AC();
      if (ctx.state === "suspended") ctx.resume().catch(() => {});
      return ctx;
    }
    function tone(freq, durationMs, type = "sine", gainVal = 0.08, delayMs = 0) {
      const c = getCtx();
      if (!c) return;
      const start = c.currentTime + delayMs / 1000;
      const osc = c.createOscillator();
      const gain = c.createGain();
      osc.type = type;
      osc.frequency.setValueAtTime(freq, start);
      gain.gain.setValueAtTime(gainVal, start);
      gain.gain.exponentialRampToValueAtTime(0.0001, start + durationMs / 1000);
      osc.connect(gain);
      gain.connect(c.destination);
      osc.start(start);
      osc.stop(start + durationMs / 1000 + 0.02);
    }
    return {
      invite() { tone(660, 110, "triangle", 0.09, 0); tone(880, 160, "triangle", 0.09, 120); },
      chat() { tone(520, 70, "sine", 0.05, 0); },
      ready() { tone(740, 80, "sine", 0.06, 0); },
      tick() { tone(440, 170, "square", 0.07, 0); },
      go() { tone(880, 380, "sawtooth", 0.09, 0); tone(1320, 380, "triangle", 0.07, 40); },
      reward() { tone(523, 100, "triangle", 0.08, 0); tone(659, 100, "triangle", 0.08, 90); tone(784, 220, "triangle", 0.09, 180); },
    };
  })();

  const $ = (sel) => document.querySelector(sel);
  const $$ = (sel) => Array.from(document.querySelectorAll(sel));

  function formatCredits(v) {
    return "Cr. " + Number(v || 0).toLocaleString("pt-BR");
  }

  function escapeHtml(str) {
    return String(str ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function showToast(msg, kind = "info") {
    const box = $("#toast-container");
    const el = document.createElement("div");
    el.className = `toast ${kind}`;
    el.textContent = msg;
    box.appendChild(el);
    setTimeout(() => el.remove(), 4200);
  }

  async function api(path, options = {}) {
    const headers = Object.assign({ "Content-Type": "application/json" }, options.headers || {});
    if (state.token) {
      headers["Authorization"] = `Bearer ${state.token}`;
    }
    const resp = await fetch(path, {
      method: options.method || "GET",
      headers,
      body: options.body ? JSON.stringify(options.body) : undefined,
    });
    const data = await resp.json().catch(() => ({}));
    if (!resp.ok) {
      if (resp.status === 401 && state.token) {
        clearSession();
      }
      throw new Error(data.error || `Erro HTTP ${resp.status}`);
    }
    return data;
  }

  function clearSession() {
    state.token = "";
    state.isGuest = false;
    state.user = null;
    state.activeRoomId = null;
    sessionStorage.removeItem("gt3_online_token");
    localStorage.removeItem("gt3_online_token");
    if (state.sse) {
      state.sse.close();
      state.sse = null;
    }
    if (state.pollTimer) {
      clearInterval(state.pollTimer);
      state.pollTimer = null;
    }
    $("#app-view").classList.add("hidden");
    $("#auth-view").classList.remove("hidden");
    $("#invite-banner").classList.add("hidden");
  }

  function setSession(token, user, isGuest = false) {
    state.token = token;
    state.isGuest = isGuest;
    state.user = user;
    if (isGuest) {
      sessionStorage.setItem("gt3_online_token", token);
    } else {
      sessionStorage.removeItem("gt3_online_token");
      localStorage.setItem("gt3_online_token", token);
    }
    $("#auth-view").classList.add("hidden");
    $("#app-view").classList.remove("hidden");
    renderTopbar();
    connectEvents();
    refreshAll();
    if (state.pollTimer) clearInterval(state.pollTimer);
    state.pollTimer = setInterval(() => {
      if (!state.token) return;
      api("/api/heartbeat", { method: "POST" }).catch(() => {});
      refreshCurrentView();
    }, 6000);
  }

  function showActivity(text) {
    const bar = $("#activity-bar");
    if (!bar) return;
    bar.textContent = text;
    bar.classList.remove("hidden");
  }

  async function launchGT3ForRoom(roomId) {
    const isLocalHost = ["127.0.0.1", "localhost"].includes(window.location.hostname);
    if (isLocalHost) {
      const res = await api("/api/launcher/start", { method: "POST", body: { room_id: roomId } });
      showToast(`GT3 aberto (porta UDP ${res.local_udp_port})! Va em Modo Arcade -> Batalha i.LINK.`, "ok");
      return res;
    }
    // Servidor remoto (LAN/VPN): busca configuracao de peers e aciona o agente local (127.0.0.1:8766)
    const dry = await api("/api/launcher/start", { method: "POST", body: { room_id: roomId, dry_run: true } });
    const env = dry.spec.env;
    const peers = env.PS2_ILINK_PEERS ? env.PS2_ILINK_PEERS.split(",").filter(Boolean) : [];
    try {
      const agentResp = await fetch("http://127.0.0.1:8766/launch", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          local_udp_port: Number(env.PS2_ILINK_PORT || 13940),
          peers,
          room_code: roomId.slice(0, 6),
          user_id: state.user ? state.user.id : "client",
          gpu_scale: 2,
        }),
      });
      const agentData = await agentResp.json();
      if (!agentResp.ok || !agentData.launched) {
        throw new Error(agentData.error || "Agente local nao conseguiu abrir o GT3.");
      }
      showToast(`GT3 aberto no seu PC (porta UDP ${agentData.local_udp_port})!`, "ok");
      return agentData;
    } catch (_) {
      showToast("Para auto-abrir o GT3 em PC remoto, inicie pela opcao [2] do JOGAR_HUB_ONLINE_GT3.cmd.", "err");
      throw new Error("Agente local 127.0.0.1:8766 indisponivel.");
    }
  }

  function runCountdownAndLaunch(roomId, trackName, seconds = 3) {
    if (state.countdownActive) return;
    state.countdownActive = true;
    const overlay = $("#countdown-overlay");
    const numEl = $("#countdown-number");
    const trackEl = $("#countdown-track");
    const subEl = $("#countdown-sub");
    const lights = [$("#light-1"), $("#light-2"), $("#light-3")];

    lights.forEach((l) => l.classList.remove("red", "green"));
    trackEl.textContent = `Pista: ${trackName || "GT3"}`;
    subEl.textContent = state.autoLaunch
      ? "O GT3 sera aberto automaticamente na largada!"
      : "Auto-GT3 desligado — clique em Abrir GT3 na sala.";
    overlay.classList.remove("hidden");

    let step = Math.max(1, Number(seconds || 3));
    const tick = () => {
      if (step > 0) {
        numEl.textContent = String(step);
        const litIndex = Math.max(0, 3 - step);
        if (lights[litIndex]) lights[litIndex].classList.add("red");
        SoundFX.tick();
        step -= 1;
        setTimeout(tick, 1000);
      } else {
        lights.forEach((l) => {
          l.classList.remove("red");
          l.classList.add("green");
        });
        numEl.textContent = "LARGADA!";
        SoundFX.go();
        if (state.autoLaunch && roomId) {
          launchGT3ForRoom(roomId).catch(() => {});
        }
        setTimeout(() => {
          overlay.classList.add("hidden");
          state.countdownActive = false;
        }, 1200);
      }
    };
    tick();
  }

  function connectEvents() {
    if (state.sse) state.sse.close();
    if (!state.token) return;
    const es = new EventSource(`/api/events?token=${encodeURIComponent(state.token)}`);
    es.onmessage = (ev) => {
      try {
        const msg = JSON.parse(ev.data);
        if (msg.type === "invite") {
          SoundFX.invite();
          showToast(`Convite de corrida recebido de ${msg.data.from_driver_name}!`, "ok");
          loadInvites();
        } else if (msg.type === "friend_request") {
          SoundFX.invite();
          showToast(`${msg.data.from_driver_name} enviou uma solicitacao de amizade!`, "ok");
          loadFriends();
        } else if (msg.type === "friend_update") {
          loadFriends();
        } else if (msg.type === "room_update") {
          SoundFX.ready();
          loadRooms();
        } else if (msg.type === "chat_message") {
          const chatMsg = msg.data && msg.data.details ? msg.data.details : null;
          if (chatMsg && chatMsg.room_id === state.activeRoomId) {
            if (!state.roomChat.some((m) => m.id === chatMsg.id)) {
              state.roomChat.push(chatMsg);
              if (!chatMsg.is_system && (!state.user || chatMsg.user_id !== state.user.id)) {
                SoundFX.chat();
              }
              renderRoomChat();
            }
          }
        } else if (msg.type === "race_countdown" || msg.type === "race_started") {
          const details = msg.data && msg.data.details ? msg.data.details : {};
          const rId = details.room_id || (msg.data && msg.data.room ? msg.data.room.id : state.activeRoomId);
          const trk = details.track_name || (msg.data && msg.data.room ? msg.data.room.track_name : "");
          loadRooms();
          runCountdownAndLaunch(rId, trk, details.countdown_seconds || 3);
        } else if (msg.type === "race_finished") {
          SoundFX.reward();
          showToast("Corrida finalizada! Creditos e estatisticas atualizados.", "ok");
          refreshAll();
        } else if (msg.type === "activity" && msg.data && msg.data.text) {
          showActivity(msg.data.text);
        }
      } catch (_) {}
    };
    state.sse = es;
  }

  // ------------------------------------------------------------------
  // Topbar & Navegacao
  // ------------------------------------------------------------------

  function renderTopbar() {
    if (!state.user) return;
    $("#top-credits").textContent = formatCredits(state.user.credits);
    $("#top-level").textContent = `Nv. ${state.user.level}`;
    $("#top-car").textContent = state.user.equipped_car_name;
    $("#top-driver").textContent = state.user.driver_name;
    const av = $("#top-avatar");
    av.textContent = state.user.avatar_icon;
    av.style.background = state.user.avatar_color;
  }

  function switchTab(tab) {
    state.activeTab = tab;
    $$(".nav-btn").forEach((b) => b.classList.toggle("active", b.dataset.tab === tab));
    $$(".tab-panel").forEach((p) => p.classList.toggle("hidden", p.id !== `tab-${tab}`));
    refreshCurrentView();
  }

  async function refreshAll() {
    await Promise.all([
      loadProfile(),
      loadPlayers(),
      loadFriends(),
      loadRooms(),
      loadInvites(),
      loadShop(),
      loadGarage(),
      loadRankings(),
    ]);
  }

  async function refreshCurrentView() {
    await Promise.all([loadInvites(), loadProfile()]);
    if (state.activeTab === "players") await loadPlayers();
    else if (state.activeTab === "friends") await loadFriends();
    else if (state.activeTab === "rooms") await loadRooms();
    else if (state.activeTab === "shop") await loadShop();
    else if (state.activeTab === "garage") await loadGarage();
    else if (state.activeTab === "rankings") await loadRankings();
  }

  // ------------------------------------------------------------------
  // Loaders & Renderers
  // ------------------------------------------------------------------

  async function loadProfile() {
    const res = await api("/api/profile");
    state.user = res.user;
    renderTopbar();
    if (state.activeTab === "profile") renderProfile();
  }

  async function loadPlayers() {
    const onlyOnline = $("#chk-only-online").checked ? "1" : "0";
    const res = await api(`/api/players/online?only_online=${onlyOnline}`);
    state.players = res.players || [];
    renderPlayers();
  }

  function renderPlayers() {
    const grid = $("#players-grid");
    if (!state.players.length) {
      grid.innerHTML = `<div class="card">Nenhum jogador encontrado no momento.</div>`;
      return;
    }
    const activeRoom = findMyActiveRoom();
    grid.innerHTML = state.players
      .map((p) => {
        const isMe = state.user && p.id === state.user.id;
        return `
        <div class="card">
          <div class="card-top">
            <div class="user-chip">
              <span class="avatar-dot" style="background:${escapeHtml(p.avatar_color)}">${escapeHtml(p.avatar_icon)}</span>
              <div>
                <div class="card-title">${escapeHtml(p.driver_name)} ${isMe ? "(Voce)" : ""}</div>
                <div class="card-sub">@${escapeHtml(p.username)} · Nv. ${p.level}</div>
              </div>
            </div>
            <span class="status-dot ${p.online ? "status-online" : "status-offline"}">
              ${p.online ? "● Online" : "○ Offline"}
            </span>
          </div>
          <div class="card-sub">Carro: <strong>${escapeHtml(p.equipped_car_name)}</strong></div>
          <div class="stat-row">
            <div><small>Vitorias</small><strong>${p.wins}</strong></div>
            <div><small>Corridas</small><strong>${p.races}</strong></div>
            <div><small>Nivel</small><strong>${p.level}</strong></div>
          </div>
          <div class="card-actions">
            <button class="btn btn-ghost btn-sm" data-view-profile="${p.id}">Ver Perfil</button>
            ${!isMe ? `<button class="btn btn-secondary btn-sm" data-add-friend="${p.id}">+ Amigo</button>` : ""}
            ${!isMe && activeRoom ? `<button class="btn btn-primary btn-sm" data-invite-user="${p.id}">Convidar</button>` : ""}
          </div>
        </div>`;
      })
      .join("");
  }

  async function loadFriends() {
    const res = await api("/api/friends");
    state.friends = res;
    const pendingCount = (res.incoming_requests || []).length;
    const badge = $("#badge-friends");
    badge.textContent = String(pendingCount);
    badge.classList.toggle("hidden", pendingCount === 0);
    renderFriends();
  }

  function renderFriends() {
    const { friends, incoming_requests, outgoing_requests } = state.friends;
    const activeRoom = findMyActiveRoom();

    $("#friends-incoming-wrap").classList.toggle("hidden", !incoming_requests.length);
    $("#friends-incoming").innerHTML = incoming_requests
      .map(
        (p) => `
      <div class="card">
        <div class="card-top">
          <div class="user-chip">
            <span class="avatar-dot" style="background:${escapeHtml(p.avatar_color)}">${escapeHtml(p.avatar_icon)}</span>
            <div><div class="card-title">${escapeHtml(p.driver_name)}</div><div class="card-sub">@${escapeHtml(p.username)}</div></div>
          </div>
        </div>
        <div class="card-actions">
          <button class="btn btn-success btn-sm" data-friend-resp="${p.id}:1">Aceitar</button>
          <button class="btn btn-danger btn-sm" data-friend-resp="${p.id}:0">Recusar</button>
        </div>
      </div>`
      )
      .join("");

    $("#friends-list").innerHTML = friends.length
      ? friends
          .map(
            (p) => `
        <div class="card">
          <div class="card-top">
            <div class="user-chip">
              <span class="avatar-dot" style="background:${escapeHtml(p.avatar_color)}">${escapeHtml(p.avatar_icon)}</span>
              <div>
                <div class="card-title">${escapeHtml(p.driver_name)}</div>
                <div class="card-sub">Nv. ${p.level} · ${escapeHtml(p.equipped_car_name)}</div>
              </div>
            </div>
            <span class="status-dot ${p.online ? "status-online" : "status-offline"}">${p.online ? "● Online" : "○ Offline"}</span>
          </div>
          <div class="card-actions">
            <button class="btn btn-ghost btn-sm" data-view-profile="${p.id}">Perfil</button>
            ${activeRoom ? `<button class="btn btn-primary btn-sm" data-invite-user="${p.id}">Convidar p/ Sala</button>` : ""}
            <button class="btn btn-danger btn-sm" data-remove-friend="${p.id}">Remover</button>
          </div>
        </div>`
          )
          .join("")
      : `<div class="card">Voce ainda nao tem amigos adicionados. Va em "Jogadores Online" para adicionar!</div>`;

    $("#friends-outgoing-wrap").classList.toggle("hidden", !outgoing_requests.length);
    $("#friends-outgoing").innerHTML = outgoing_requests
      .map(
        (p) => `
      <div class="card">
        <div class="card-title">${escapeHtml(p.driver_name)}</div>
        <div class="card-sub">Aguardando resposta...</div>
      </div>`
      )
      .join("");
  }

  function findMyActiveRoom() {
    if (!state.user) return null;
    return state.rooms.find((r) => r.members.some((m) => m.user_id === state.user.id)) || null;
  }

  async function loadRooms() {
    const res = await api("/api/rooms");
    state.rooms = res.rooms || [];
    const mine = findMyActiveRoom();
    const prevId = state.activeRoomId;
    state.activeRoomId = mine ? mine.id : null;
    if (state.activeRoomId && (prevId !== state.activeRoomId || !state.roomChat.length)) {
      await loadRoomChat(state.activeRoomId);
    } else if (!state.activeRoomId) {
      state.roomChat = [];
    }
    renderRooms();
    if (state.activeTab === "players") renderPlayers();
    if (state.activeTab === "friends") renderFriends();
  }

  async function loadRoomChat(roomId) {
    try {
      const res = await api(`/api/rooms/${roomId}/chat`);
      state.roomChat = res.messages || [];
      renderRoomChat();
    } catch (_) {}
  }

  function renderRoomChat() {
    const box = $("#room-chat-messages");
    if (!box) return;
    box.innerHTML = state.roomChat.length
      ? state.roomChat
          .map((m) =>
            m.is_system
              ? `<div class="chat-msg sys">${escapeHtml(m.message)}</div>`
              : `<div class="chat-msg"><strong>${escapeHtml(m.sender_name)}:</strong> ${escapeHtml(m.message)}</div>`
          )
          .join("")
      : `<div class="chat-msg sys">Chat da sala pronto. Combine a pista ou os carros com os pilotos!</div>`;
    box.scrollTop = box.scrollHeight;
  }

  function renderRooms() {
    const mine = findMyActiveRoom();
    const activeWrap = $("#active-room-panel");
    if (mine) {
      activeWrap.classList.remove("hidden");
      const meMember = mine.members.find((m) => m.user_id === state.user.id);
      const isHost = mine.host_id === state.user.id;
      const trackOptions = state.meta.tracks
        .map((t) => `<option value="${escapeHtml(t)}" ${t === mine.track_name ? "selected" : ""}>${escapeHtml(t)}</option>`)
        .join("");

      const standingsInputs = mine.members
        .map(
          (m, idx) => `
          <div style="display:flex;align-items:center;justify-content:space-between;gap:8px;margin:4px 0;">
            <span>${escapeHtml(m.driver_name)}</span>
            <input type="number" min="1" max="6" value="${idx + 1}" data-standing-user="${m.user_id}" style="width:76px;padding:6px;" />
          </div>`
        )
        .join("");

      activeWrap.innerHTML = `
        <div class="card" style="border-color: var(--blue);">
          <div class="card-top">
            <div>
              <div class="card-title">Sala Atual: ${escapeHtml(mine.name)} <span class="pill" style="margin-left:6px;">Codigo: ${escapeHtml(mine.code)}</span></div>
              <div class="card-sub">${mine.is_private ? "Privada" : "Publica"} · Pista: <strong>${escapeHtml(mine.track_name)}</strong> · ${mine.laps} voltas · Status: <strong>${escapeHtml(mine.status)}</strong></div>
            </div>
            <button class="btn btn-danger btn-sm" data-leave-room="${mine.id}">Sair da Sala</button>
          </div>

          <div>
            <strong>Participantes (${mine.member_count}/${mine.max_players}):</strong>
            <div class="card-grid" style="margin-top:8px;">
              ${mine.members
                .map(
                  (m) => `
                <div class="card" style="background:var(--panel-alt);padding:10px;">
                  <div class="card-top">
                    <span>${escapeHtml(m.avatar_icon)} <strong>${escapeHtml(m.driver_name)}</strong> ${m.is_host ? "👑" : ""}</span>
                    <span class="status-dot ${m.ready ? "status-online" : "status-offline"}">${m.ready ? "Pronto" : "Aguardando"}</span>
                  </div>
                  <div class="card-sub">${escapeHtml(m.car_name)} · UDP ${escapeHtml(m.udp_host)}:${m.udp_port}</div>
                </div>`
                )
                .join("")}
            </div>
          </div>

          ${
            isHost
              ? `<div style="display:flex;gap:10px;flex-wrap:wrap;align-items:end;border-top:1px solid var(--border);padding-top:10px;">
                  <label style="min-width:210px;">Alterar Pista <select id="active-room-track">${trackOptions}</select></label>
                  <label style="width:90px;">Voltas <input type="number" id="active-room-laps" min="1" max="99" value="${mine.laps}" /></label>
                  <button class="btn btn-ghost btn-sm" id="btn-save-room-settings">Salvar Configuracao</button>
                </div>`
              : ""
          }

          <div class="card-actions" style="border-top:1px solid var(--border);padding-top:10px;">
            ${!isHost ? `<button class="btn ${meMember && meMember.ready ? "btn-ghost" : "btn-success"}" id="btn-toggle-ready">${meMember && meMember.ready ? "Cancelar Pronto" : "Marcar Pronto"}</button>` : ""}
            ${isHost ? `<button class="btn btn-primary" id="btn-start-room">🚀 Iniciar Corrida (3-2-1)</button>` : ""}
            <button class="btn btn-secondary" id="btn-launch-gt3">🎮 Abrir GT3 Agora (i.LINK UDP)</button>
          </div>

          <div class="chat-box">
            <strong style="font-size:0.86rem;">💬 Chat ao Vivo da Sala</strong>
            <div id="room-chat-messages" class="chat-messages"></div>
            <form id="form-room-chat" class="chat-form">
              <input type="text" id="input-room-chat" maxlength="240" placeholder="Digite uma mensagem para a sala..." autocomplete="off" />
              <button type="submit" class="btn btn-secondary btn-sm">Enviar</button>
            </form>
          </div>

          ${
            isHost
              ? `<div style="border-top:1px solid var(--border);padding-top:10px;">
                  <strong>Finalizar Corrida &amp; Distribuir Creditos (10k / 7k / 5k / 3k / 1k):</strong>
                  <div id="standings-inputs" style="max-width:340px;margin:8px 0;">${standingsInputs}</div>
                  <button class="btn btn-success btn-sm" id="btn-finish-race">Confirmar Classificacao e Pagar Recompensas</button>
                </div>`
              : ""
          }
        </div>`;

      const btnReady = $("#btn-toggle-ready");
      if (btnReady) {
        btnReady.onclick = async () => {
          try {
            await api(`/api/rooms/${mine.id}/ready`, { method: "POST", body: { ready: !(meMember && meMember.ready) } });
            await loadRooms();
          } catch (e) { showToast(e.message, "err"); }
        };
      }
      const btnSettings = $("#btn-save-room-settings");
      if (btnSettings) {
        btnSettings.onclick = async () => {
          try {
            await api(`/api/rooms/${mine.id}/settings`, {
              method: "PATCH",
              body: {
                track_name: $("#active-room-track").value,
                laps: Number($("#active-room-laps").value),
              },
            });
            showToast("Configuracao da sala atualizada!", "ok");
            await loadRooms();
          } catch (e) { showToast(e.message, "err"); }
        };
      }
      const btnStart = $("#btn-start-room");
      if (btnStart) {
        btnStart.onclick = async () => {
          try {
            await api(`/api/rooms/${mine.id}/start`, { method: "POST" });
            await loadRooms();
          } catch (e) { showToast(e.message, "err"); }
        };
      }
      const btnLaunch = $("#btn-launch-gt3");
      if (btnLaunch) {
        btnLaunch.onclick = async () => {
          try {
            await launchGT3ForRoom(mine.id);
          } catch (e) { showToast(e.message, "err"); }
        };
      }
      const chatForm = $("#form-room-chat");
      if (chatForm) {
        chatForm.onsubmit = async (ev) => {
          ev.preventDefault();
          const inp = $("#input-room-chat");
          const text = (inp.value || "").trim();
          if (!text) return;
          inp.value = "";
          try {
            await api(`/api/rooms/${mine.id}/chat`, { method: "POST", body: { message: text } });
          } catch (e) { showToast(e.message, "err"); }
        };
      }
      renderRoomChat();
      const btnFinish = $("#btn-finish-race");
      if (btnFinish) {
        btnFinish.onclick = async () => {
          const standings = $$("#standings-inputs input").map((inp) => ({
            user_id: inp.dataset.standingUser,
            position: Number(inp.value),
          }));
          try {
            const res = await api(`/api/rooms/${mine.id}/finish`, { method: "POST", body: { standings } });
            const summary = res.payouts.map((p) => `${p.position}º ${p.driver_name} (+${formatCredits(p.credits_awarded)})`).join(" | ");
            showToast(`Recompensas distribuidas: ${summary}`, "ok");
            await refreshAll();
          } catch (e) { showToast(e.message, "err"); }
        };
      }
    } else {
      activeWrap.classList.add("hidden");
      activeWrap.innerHTML = "";
    }

    const list = $("#rooms-list");
    list.innerHTML = state.rooms.length
      ? state.rooms
          .map(
            (r) => `
        <div class="card">
          <div class="card-top">
            <div class="card-title">${escapeHtml(r.name)}</div>
            <span class="pill">${r.member_count}/${r.max_players}</span>
          </div>
          <div class="card-sub">Pista: <strong>${escapeHtml(r.track_name)}</strong> · ${r.laps} voltas</div>
          <div class="card-sub">Codigo: <strong>${escapeHtml(r.code)}</strong> · ${r.is_private ? "Privada" : "Publica"}</div>
          <div class="card-actions">
            ${mine && mine.id === r.id ? `<span class="status-dot status-online">Voce esta aqui</span>` : `<button class="btn btn-secondary btn-sm" data-join-room="${r.id}">Entrar</button>`}
          </div>
        </div>`
          )
          .join("")
      : `<div class="card">Nenhuma sala aberta no momento. Crie uma sala acima!</div>`;
  }

  async function loadInvites() {
    const res = await api("/api/invites");
    state.invites = res.invites || [];
    const badge = $("#badge-invites");
    badge.textContent = String(state.invites.length);
    badge.classList.toggle("hidden", state.invites.length === 0);
    renderInviteBanner();
  }

  function renderInviteBanner() {
    const banner = $("#invite-banner");
    if (!state.invites.length) {
      banner.classList.add("hidden");
      return;
    }
    const inv = state.invites[0];
    banner.classList.remove("hidden");
    banner.innerHTML = `
      <div style="font-weight:700;margin-bottom:4px;">🏁 Convite de Corrida</div>
      <div style="font-size:0.86rem;color:var(--muted);margin-bottom:10px;">
        <strong>${escapeHtml(inv.from_driver_name)}</strong> convidou voce para <strong>${escapeHtml(inv.room_name)}</strong><br/>
        Pista: ${escapeHtml(inv.track_name)} (${inv.laps} voltas)
      </div>
      <div style="display:flex;gap:8px;">
        <button class="btn btn-success btn-sm" data-invite-resp="${inv.id}:1">Aceitar e Entrar</button>
        <button class="btn btn-danger btn-sm" data-invite-resp="${inv.id}:0">Recusar</button>
      </div>`;
  }

  async function loadShop() {
    const res = await api("/api/shop");
    state.shop = res.cars || [];
    const filter = $("#shop-category-filter");
    const currentVal = filter.value || "ALL";
    const cats = Array.from(new Set(state.shop.map((c) => c.category)));
    filter.innerHTML = `<option value="ALL">Todas as categorias</option>` + cats.map((c) => `<option value="${escapeHtml(c)}">${escapeHtml(c)}</option>`).join("");
    filter.value = cats.includes(currentVal) ? currentVal : "ALL";
    renderShop();
  }

  function renderShop() {
    const cat = $("#shop-category-filter").value;
    const cars = cat === "ALL" ? state.shop : state.shop.filter((c) => c.category === cat);
    $("#shop-grid").innerHTML = cars
      .map(
        (c) => `
      <div class="card">
        <div class="car-swatch" style="background:${escapeHtml(c.color)}"></div>
        <div class="card-title">${escapeHtml(c.name)}</div>
        <div class="card-sub">${escapeHtml(c.brand)} · ${escapeHtml(c.category)} · ${escapeHtml(c.drivetrain)} · ${c.hp} HP</div>
        <div class="price-tag">${formatCredits(c.price)}</div>
        <div class="card-actions">
          ${c.owned ? `<span class="status-dot status-online">Na Garagem</span>` : `<button class="btn btn-primary btn-sm" data-buy-car="${c.id}">Comprar Carro</button>`}
        </div>
      </div>`
      )
      .join("");
  }

  async function loadGarage() {
    const res = await api("/api/garage");
    state.garage = res.cars || [];
    renderGarage();
  }

  function renderGarage() {
    $("#garage-grid").innerHTML = state.garage
      .map(
        (c) => `
      <div class="card" style="${c.equipped ? "border-color: var(--green);" : ""}">
        <div class="car-swatch" style="background:${escapeHtml(c.custom_color)}"></div>
        <div class="card-title">${escapeHtml(c.name)}</div>
        <div class="card-sub">${escapeHtml(c.brand)} · ${escapeHtml(c.category)} · ${escapeHtml(c.drivetrain)} · ${c.hp} HP</div>
        <div class="card-actions">
          ${c.equipped ? `<span class="status-dot status-online">★ Carro Ativo</span>` : `<button class="btn btn-secondary btn-sm" data-equip-car="${c.car_id}">Equipar Carro</button>`}
        </div>
      </div>`
      )
      .join("");
  }

  async function loadRankings() {
    const sort = $("#ranking-sort").value || "wins";
    const res = await api(`/api/rankings?sort=${encodeURIComponent(sort)}`);
    state.rankings = res.rankings || [];
    $("#rankings-body").innerHTML = state.rankings
      .map(
        (r) => `
      <tr data-view-profile="${r.id}">
        <td><strong>#${r.rank}</strong></td>
        <td>${escapeHtml(r.avatar_icon)} ${escapeHtml(r.driver_name)} <small style="color:var(--muted)">@${escapeHtml(r.username)}</small></td>
        <td><span class="status-dot ${r.online ? "status-online" : "status-offline"}">${r.online ? "Online" : "Offline"}</span></td>
        <td>Nv. ${r.level}</td>
        <td><strong>${r.wins}</strong></td>
        <td>${r.races}</td>
        <td>${r.win_rate}%</td>
        <td>${formatCredits(r.credits)}</td>
        <td>${escapeHtml(r.equipped_car_name)}</td>
      </tr>`
      )
      .join("");
  }

  function renderProfile() {
    if (!state.user) return;
    const u = state.user;
    const avatarOpts = state.meta.avatars
      .map((a) => `<option value="${a.id}" ${a.id === u.avatar ? "selected" : ""}>${a.icon} ${a.label}</option>`)
      .join("");
    const racesHtml = (u.recent_races || []).length
      ? u.recent_races
          .map(
            (r) => `<li><strong>${r.position}º lugar</strong> em ${escapeHtml(r.track_name)} (${escapeHtml(r.car_name)}) — +${formatCredits(r.credits_awarded)} / +${r.xp_awarded} XP</li>`
          )
          .join("")
      : `<li style="color:var(--muted)">Nenhuma corrida concluida ainda.</li>`;

    $("#profile-container").innerHTML = `
      <div class="rooms-top-grid">
        <div class="card">
          <div class="card-top">
            <div class="user-chip">
              <span class="avatar-dot" style="width:44px;height:44px;font-size:1.4rem;background:${escapeHtml(u.avatar_color)}">${escapeHtml(u.avatar_icon)}</span>
              <div>
                <div class="card-title">${escapeHtml(u.driver_name)}</div>
                <div class="card-sub">@${escapeHtml(u.username)} · ID: ${escapeHtml(u.id)}</div>
              </div>
            </div>
          </div>
          <div class="stat-row">
            <div><small>Creditos</small><strong>${formatCredits(u.credits)}</strong></div>
            <div><small>Nivel / XP</small><strong>Nv. ${u.level} (${u.xp})</strong></div>
            <div><small>Vitorias / Corridas</small><strong>${u.wins} / ${u.races}</strong></div>
          </div>
          <div class="card-sub">Carro ativo: <strong>${escapeHtml(u.equipped_car_name)}</strong> · Carros na garagem: <strong>${u.garage_count ?? state.garage.length}</strong></div>
        </div>

        <form id="form-update-profile" class="card form-card">
          <h3>Editar Piloto</h3>
          <label>Nome de Piloto <input type="text" name="driver_name" value="${escapeHtml(u.driver_name)}" required /></label>
          <label>Avatar <select name="avatar">${avatarOpts}</select></label>
          <button type="submit" class="btn btn-primary">Salvar Perfil</button>
        </form>
      </div>
      <div class="section-block card">
        <h3>Historico Recente de Corridas</h3>
        <ul style="margin:0;padding-left:18px;line-height:1.8;">${racesHtml}</ul>
      </div>`;

    $("#form-update-profile").onsubmit = async (e) => {
      e.preventDefault();
      const fd = new FormData(e.target);
      try {
        await api("/api/profile", {
          method: "PATCH",
          body: { driver_name: fd.get("driver_name"), avatar: fd.get("avatar") },
        });
        showToast("Perfil atualizado!", "ok");
        await loadProfile();
      } catch (err) {
        showToast(err.message, "err");
      }
    };
  }

  async function openPlayerModal(userId) {
    try {
      const res = await api(`/api/players/${encodeURIComponent(userId)}`);
      const p = res.player;
      const races = (p.recent_races || []).length
        ? p.recent_races.map((r) => `<li>${r.position}º em ${escapeHtml(r.track_name)} (+${formatCredits(r.credits_awarded)})</li>`).join("")
        : `<li style="color:var(--muted)">Sem corridas registradas.</li>`;
      $("#player-modal-body").innerHTML = `
        <div class="user-chip" style="margin-bottom:12px;">
          <span class="avatar-dot" style="width:44px;height:44px;font-size:1.4rem;background:${escapeHtml(p.avatar_color)}">${escapeHtml(p.avatar_icon)}</span>
          <div>
            <div class="card-title">${escapeHtml(p.driver_name)}</div>
            <div class="card-sub">@${escapeHtml(p.username)} · ${p.online ? "Online" : "Offline"}</div>
          </div>
        </div>
        <div class="stat-row" style="margin-bottom:12px;">
          <div><small>Nivel</small><strong>${p.level}</strong></div>
          <div><small>Vitorias</small><strong>${p.wins}</strong></div>
          <div><small>Corridas</small><strong>${p.races}</strong></div>
        </div>
        <p style="font-size:0.9rem;">Carro atual: <strong>${escapeHtml(p.equipped_car_name)}</strong> (${p.equipped_car_hp} HP)</p>
        <p style="font-size:0.9rem;">Carros na garagem: <strong>${p.garage_count}</strong></p>
        <h4 style="margin:12px 0 6px;">Ultimas Corridas</h4>
        <ul style="margin:0;padding-left:18px;font-size:0.86rem;line-height:1.7;">${races}</ul>`;
      $("#player-modal").classList.remove("hidden");
    } catch (e) {
      showToast(e.message, "err");
    }
  }

  // ------------------------------------------------------------------
  // Eventos Globais & Bootstrap
  // ------------------------------------------------------------------

  document.addEventListener("click", async (e) => {
    const t = e.target.closest("[data-view-profile],[data-add-friend],[data-friend-resp],[data-remove-friend],[data-invite-user],[data-invite-resp],[data-join-room],[data-leave-room],[data-buy-car],[data-equip-car]");
    if (!t) return;
    try {
      if (t.dataset.viewProfile) {
        await openPlayerModal(t.dataset.viewProfile);
      } else if (t.dataset.addFriend) {
        await api("/api/friends/request", { method: "POST", body: { target_user_id: t.dataset.addFriend } });
        showToast("Solicitacao de amizade enviada!", "ok");
        await loadFriends();
      } else if (t.dataset.friendResp) {
        const [reqId, acc] = t.dataset.friendResp.split(":");
        await api("/api/friends/respond", { method: "POST", body: { requester_id: reqId, accept: acc === "1" } });
        showToast(acc === "1" ? "Amizade aceita!" : "Solicitacao recusada.", "ok");
        await loadFriends();
      } else if (t.dataset.removeFriend) {
        await api(`/api/friends/${t.dataset.removeFriend}`, { method: "DELETE" });
        showToast("Amigo removido.", "ok");
        await loadFriends();
      } else if (t.dataset.inviteUser) {
        const mine = findMyActiveRoom();
        if (!mine) {
          showToast("Crie ou entre em uma sala primeiro para convidar.", "err");
          return;
        }
        await api("/api/invites", { method: "POST", body: { room_id: mine.id, to_user_id: t.dataset.inviteUser } });
        showToast("Convite enviado!", "ok");
      } else if (t.dataset.inviteResp) {
        const [invId, acc] = t.dataset.inviteResp.split(":");
        await api(`/api/invites/${invId}/respond`, { method: "POST", body: { accept: acc === "1" } });
        showToast(acc === "1" ? "Voce entrou na sala!" : "Convite recusado.", "ok");
        await loadInvites();
        await loadRooms();
        if (acc === "1") switchTab("rooms");
      } else if (t.dataset.joinRoom) {
        await api(`/api/rooms/${t.dataset.joinRoom}/join`, { method: "POST" });
        showToast("Voce entrou na sala!", "ok");
        await loadRooms();
      } else if (t.dataset.leaveRoom) {
        await api(`/api/rooms/${t.dataset.leaveRoom}/leave`, { method: "POST" });
        showToast("Voce saiu da sala.", "ok");
        await loadRooms();
      } else if (t.dataset.buyCar) {
        const res = await api("/api/shop/buy", { method: "POST", body: { car_id: t.dataset.buyCar } });
        SoundFX.reward();
        showToast(`Carro comprado: ${res.car.name}!`, "ok");
        await Promise.all([loadProfile(), loadShop(), loadGarage()]);
      } else if (t.dataset.equipCar) {
        await api("/api/garage/equip", { method: "POST", body: { car_id: t.dataset.equipCar } });
        SoundFX.ready();
        showToast("Carro equipado com sucesso!", "ok");
        await Promise.all([loadProfile(), loadGarage()]);
      }
    } catch (err) {
      showToast(err.message, "err");
    }
  });

  $("#player-modal-close").onclick = () => $("#player-modal").classList.add("hidden");
  $("#player-modal-x").onclick = () => $("#player-modal").classList.add("hidden");

  $$(".auth-tab").forEach((btn) => {
    btn.onclick = () => {
      $$(".auth-tab").forEach((b) => b.classList.remove("active"));
      btn.classList.add("active");
      const target = btn.dataset.authTab;
      $("#form-login").classList.toggle("hidden", target !== "login");
      $("#form-register").classList.toggle("hidden", target !== "register");
      $("#form-recover").classList.toggle("hidden", target !== "recover");
      $("#auth-error").classList.add("hidden");
    };
  });

  $("#btn-guest-login").onclick = async () => {
    $("#auth-error").classList.add("hidden");
    try {
      const res = await api("/api/auth/guest", { method: "POST", body: {} });
      setSession(res.token, res.user, true);
      showToast(`Entrou como ${res.user.driver_name}! Pode testar tudo agora.`, "ok");
    } catch (err) {
      $("#auth-error").textContent = err.message;
      $("#auth-error").classList.remove("hidden");
    }
  };

  $("#form-login").onsubmit = async (e) => {
    e.preventDefault();
    $("#auth-error").classList.add("hidden");
    const fd = new FormData(e.target);
    try {
      const res = await api("/api/auth/login", {
        method: "POST",
        body: { username: fd.get("username"), password: fd.get("password") },
      });
      setSession(res.token, res.user);
    } catch (err) {
      $("#auth-error").textContent = err.message;
      $("#auth-error").classList.remove("hidden");
    }
  };

  $("#form-register").onsubmit = async (e) => {
    e.preventDefault();
    $("#auth-error").classList.add("hidden");
    const fd = new FormData(e.target);
    try {
      const res = await api("/api/auth/register", {
        method: "POST",
        body: {
          username: fd.get("username"),
          driver_name: fd.get("driver_name"),
          password: fd.get("password"),
          avatar: fd.get("avatar"),
        },
      });
      alert(`Conta criada!\nGuarde seu codigo de recuperacao de senha:\n\n${res.recovery_code}`);
      setSession(res.token, res.user);
    } catch (err) {
      $("#auth-error").textContent = err.message;
      $("#auth-error").classList.remove("hidden");
    }
  };

  $("#form-recover").onsubmit = async (e) => {
    e.preventDefault();
    $("#auth-error").classList.add("hidden");
    $("#recovery-code-box").classList.add("hidden");
    const fd = new FormData(e.target);
    try {
      const res = await api("/api/auth/recover", {
        method: "POST",
        body: {
          username: fd.get("username"),
          recovery_code: fd.get("recovery_code"),
          new_password: fd.get("new_password"),
        },
      });
      $("#recovery-code-box").innerHTML = `Senha redefinida! Novo codigo de recuperacao: <strong>${escapeHtml(res.new_recovery_code)}</strong>. Agora faca login.`;
      $("#recovery-code-box").classList.remove("hidden");
    } catch (err) {
      $("#auth-error").textContent = err.message;
      $("#auth-error").classList.remove("hidden");
    }
  };

  $("#btn-logout").onclick = async () => {
    try { await api("/api/auth/logout", { method: "POST" }); } catch (_) {}
    clearSession();
  };

  function syncToggleButtons() {
    const sBtn = $("#btn-toggle-sound");
    if (sBtn) sBtn.textContent = state.soundEnabled ? "🔊 Som" : "🔇 Mudo";
    const aBtn = $("#btn-toggle-autolaunch");
    if (aBtn) aBtn.textContent = state.autoLaunch ? "🚀 Auto-GT3: ON" : "🚀 Auto-GT3: OFF";
  }

  $("#btn-toggle-sound").onclick = () => {
    state.soundEnabled = !state.soundEnabled;
    localStorage.setItem("gt3_sound_enabled", state.soundEnabled ? "1" : "0");
    syncToggleButtons();
    if (state.soundEnabled) SoundFX.ready();
  };

  $("#btn-toggle-autolaunch").onclick = () => {
    state.autoLaunch = !state.autoLaunch;
    localStorage.setItem("gt3_auto_launch", state.autoLaunch ? "1" : "0");
    syncToggleButtons();
  };

  $("#btn-quick-match").onclick = async () => {
    try {
      const res = await api("/api/matchmaking/quick", { method: "POST", body: {} });
      SoundFX.invite();
      const msg =
        res.action === "joined"
          ? `Matchmaking: voce entrou em "${res.room.name}" e ja esta Pronto!`
          : res.action === "created"
          ? `Matchmaking: nova sala "${res.room.name}" criada! Aguardando pilotos.`
          : `Voce ja esta na sala "${res.room.name}".`;
      showToast(msg, "ok");
      await loadRooms();
      switchTab("rooms");
    } catch (err) {
      showToast(err.message, "err");
    }
  };
  syncToggleButtons();

  $$(".nav-btn").forEach((b) => (b.onclick = () => switchTab(b.dataset.tab)));
  $("#chk-only-online").onchange = () => loadPlayers();
  $("#shop-category-filter").onchange = () => renderShop();
  $("#ranking-sort").onchange = () => loadRankings();

  $("#form-create-room").onsubmit = async (e) => {
    e.preventDefault();
    const fd = new FormData(e.target);
    try {
      await api("/api/rooms", {
        method: "POST",
        body: {
          name: fd.get("name"),
          track_name: fd.get("track_name"),
          laps: Number(fd.get("laps")),
          max_players: Number(fd.get("max_players")),
          udp_host: fd.get("udp_host") || "",
          is_private: fd.get("is_private") === "on",
        },
      });
      showToast("Sala criada!", "ok");
      await loadRooms();
    } catch (err) {
      showToast(err.message, "err");
    }
  };

  $("#form-join-code").onsubmit = async (e) => {
    e.preventDefault();
    const fd = new FormData(e.target);
    try {
      await api("/api/rooms/join-code", {
        method: "POST",
        body: { code: fd.get("code"), udp_host: fd.get("udp_host") || "" },
      });
      showToast("Voce entrou na sala!", "ok");
      await loadRooms();
    } catch (err) {
      showToast(err.message, "err");
    }
  };

  async function init() {
    try {
      state.meta = await api("/api/meta");
      $("#register-avatar-select").innerHTML = state.meta.avatars
        .map((a) => `<option value="${a.id}">${a.icon} ${a.label}</option>`)
        .join("");
      $("#room-track-select").innerHTML = state.meta.tracks
        .map((t) => `<option value="${escapeHtml(t)}">${escapeHtml(t)}</option>`)
        .join("");
    } catch (_) {}

    if (state.token) {
      try {
        const res = await api("/api/profile");
        setSession(state.token, res.user);
      } catch (_) {
        clearSession();
      }
    }
  }

  init();
})();
