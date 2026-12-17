/* Giao diện web cho Đấu trường tri thức.
 * Mỗi tab trình duyệt là một kết nối WebSocket, cổng web nối nó tới server C
 * bằng một kết nối TCP riêng. Trình duyệt gửi và nhận đúng các dòng giao thức
 * trong docs/protocol.md; server vẫn quyết định mọi luật chơi. */
"use strict";

const $ = (id) => document.getElementById(id);
const LAMP_COUNT = 30;

const MESSAGES = {
  USER_EXISTS: "Tên này đã có người dùng. Chọn tên khác hoặc chuyển sang Đăng nhập.",
  WRONG_CREDENTIAL: "Sai tên người chơi hoặc mật khẩu.",
  ALREADY_LOGGED_IN: "Tài khoản này đang đăng nhập ở một cửa sổ khác.",
  LOGIN_REQUIRED: "Phiên đăng nhập đã hết. Hãy đăng nhập lại.",
  BAD_REQUEST: "Dữ liệu không hợp lệ. Tên chỉ gồm chữ không dấu, số, dấu _ hoặc -.",
  ROOM_FULL: "Phòng đã đủ 100 người.",
  GAME_RUNNING: "Ván đang diễn ra. Hãy chờ ván này kết thúc rồi vào phòng.",
  NOT_HOST: "Chỉ chủ phòng (người vào phòng sớm nhất) mới bắt đầu được ván.",
  NOT_ENOUGH_PLAYERS: "Cần ít nhất 2 người trong phòng để bắt đầu.",
  NO_QUESTIONS: "Server chưa có ngân hàng câu hỏi (data/questions.txt).",
  TIMEOUT: "Hết giờ, đáp án không được tính.",
  NOT_ALLOWED: "Bạn không còn trong lượt chơi này.",
  STALE_QUESTION: "Câu hỏi này đã qua.",
  ALREADY_ANSWERED: "Bạn đã trả lời câu này rồi.",
  NO_SKIP_LEFT: "Bạn đã dùng hết 2 lần bỏ qua.",
  NOT_MAIN: "Chỉ người chơi chính mới được bỏ qua câu hỏi.",
  STORAGE_ERROR: "Server không ghi được dữ liệu tài khoản. Thử lại sau.",
  UNSUPPORTED_COMMAND: "Server không hỗ trợ lệnh này.",
};

const state = {
  ws: null,
  connected: false,
  queue: [],
  user: null,
  credentials: null,
  mode: "login",
  inRoom: false,
  players: [],
  playerParts: null,
  board: [],
  boardDraft: null,
  game: null,
  timer: null,
};

/* ---------- Kết nối ---------- */

function connect() {
  const scheme = location.protocol === "https:" ? "wss" : "ws";
  const ws = new WebSocket(`${scheme}://${location.host}/ws`);
  state.ws = ws;
  setConnection("connecting", "Đang kết nối…");
  ws.onmessage = (event) => onLine(String(event.data));
  ws.onclose = () => {
    if (state.ws !== ws) return;
    const wasConnected = state.connected;
    resetSession();
    setConnection("closed", "Mất kết nối");
    if (!$("offline").hidden) return;
    $("offline-text").textContent = wasConnected
      ? "Kết nối tới server game đã đóng. Phiên đăng nhập kết thúc, hãy kết nối lại rồi đăng nhập."
      : "Không mở được kết nối tới cổng web. Hãy kiểm tra lệnh python3 web/gateway.py còn chạy.";
    $("offline").hidden = false;
  };
}

function setConnection(kind, text) {
  $("conn").dataset.state = kind;
  $("conn").textContent = text;
}

function send(line) {
  if (!state.ws || state.ws.readyState !== WebSocket.OPEN) {
    toast("Chưa kết nối tới server.", "error");
    return false;
  }
  state.ws.send(line);
  state.queue.push(line.split("|")[0]);
  journal(line, "out");
  return true;
}

function resetSession() {
  state.connected = false;
  state.queue = [];
  state.user = null;
  state.inRoom = false;
  state.players = [];
  state.board = [];
  state.game = null;
  stopTimer();
  render();
}

/* ---------- Nhận dòng từ server ---------- */

function onLine(line) {
  if (line !== "PONG") journal(line, "in");
  if (line.startsWith("GATEWAY|")) return onGateway(line.slice(8));
  if (line === "PONG" || /^\d{3}\|/.test(line)) {
    const command = state.queue.shift();
    if (line === "PONG") return;
    const [code, reason] = line.split("|");
    return onReply(command, Number(code), reason);
  }
  onEvent(line.split("|"));
}

function onGateway(kind) {
  if (kind === "CONNECTED") {
    state.connected = true;
    $("offline").hidden = true;
    setConnection("open", "Đã kết nối");
  } else if (kind === "SERVER_UNAVAILABLE") {
    $("offline-text").textContent =
      "Cổng web không kết nối được server game. Hãy chạy server trước (Run Task → run server) rồi bấm Kết nối lại.";
    $("offline").hidden = false;
  } else if (kind === "BAD_MESSAGE") {
    toast("Tin nhắn quá dài hoặc chứa ký tự xuống dòng.", "error");
  }
}

function onReply(command, code, reason) {
  const ok = code >= 200 && code < 300;
  const handlers = {
    REGISTER: () => {
      if (!ok) return fail(reason);
      toast("Đã tạo tài khoản. Đang đăng nhập…");
      send(`LOGIN|${state.credentials.user}|${state.credentials.pass}`);
    },
    LOGIN: () => {
      if (!ok) return fail(reason);
      state.user = state.credentials.user;
      state.credentials = null;
      $("password").value = "";
      render();
    },
    LOGOUT: () => ok && resetToAuth(),
    JOIN: () => (ok ? ((state.inRoom = true), render()) : fail(reason)),
    LEAVE: () => {
      if (!ok) return fail(reason);
      state.inRoom = false;
      state.players = [];
      render();
    },
    START: () => ok || fail(reason),
    ANSWER: () => onAnswerReply(ok, reason),
    SKIP: () => onSkipReply(ok, reason),
  };
  (handlers[command] || (() => ok || fail(reason)))();
}

function fail(reason) {
  toast(MESSAGES[reason] || `Server báo lỗi: ${reason}`, "error");
  if (state.credentials && !state.user) state.credentials = null;
  render();
}

function resetToAuth() {
  state.user = null;
  state.inRoom = false;
  state.players = [];
  state.board = [];
  state.game = null;
  stopTimer();
  render();
}

function onEvent(fields) {
  const [name] = fields;
  const handlers = {
    PLAYERS: () => {
      state.players = fields[2] ? fields[2].split(",") : [];
      render();
    },
    PLAYERS_BEGIN: () => (state.playerParts = []),
    PLAYERS_PART: () => state.playerParts && state.playerParts.push(...fields[1].split(",")),
    PLAYERS_END: () => {
      state.players = state.playerParts || [];
      state.playerParts = null;
      render();
    },
    QUESTION: () => onQuestion(fields),
    ROLE: () => onRole(fields),
    TURN_RESULT: () => onTurnResult(fields),
    ELIMINATED: () => onEliminated(fields[1]),
    SCOREBOARD_BEGIN: () => (state.boardDraft = []),
    SCORE: () =>
      state.boardDraft &&
      state.boardDraft.push({ name: fields[1], points: Number(fields[2]), status: fields[3] }),
    SCOREBOARD_END: () => {
      const before = new Map(state.board.map((row) => [row.name, row.points]));
      state.board = (state.boardDraft || []).map((row) => ({
        ...row,
        delta: before.has(row.name) ? row.points - before.get(row.name) : 0,
      }));
      state.boardDraft = null;
      renderSide();
    },
    GAME_OVER: () => onGameOver(fields),
  };
  if (handlers[name]) handlers[name]();
}

/* ---------- Ván chơi ---------- */

function newGame() {
  return { role: null, mainName: null, eliminated: false, skipsLeft: 2, over: false, myPoints: 10 };
}

function onQuestion(fields) {
  const [, qid, kind, secs, text, ...options] = fields;
  if (!state.game || state.game.over) {
    state.game = newGame();
    state.board = [];
    $("result").open && $("result").close();
  }
  Object.assign(state.game, {
    qid,
    kind,
    secs: Number(secs),
    deadline: performance.now() + Number(secs) * 1000,
    text,
    options,
    picked: null,
    correct: null,
    message: kind === "QUALIFY"
      ? "Vòng loại: trả lời đúng nhanh nhất để trở thành người chơi chính."
      : "Chọn đáp án trước khi hết giờ.",
  });
  startTimer();
  render();
}

function onRole(fields) {
  const game = state.game || (state.game = newGame());
  const mainName = fields[1] === "MAIN" ? state.user : fields[2];
  if (game.role !== fields[1] || game.mainName !== mainName) {
    toast(fields[1] === "MAIN" ? "Bạn là người chơi chính!" : `Người chơi chính: ${mainName}`);
  }
  game.role = fields[1];
  game.mainName = mainName;
  render();
}

function choose(choice) {
  const game = state.game;
  if (!game || game.over || game.eliminated || game.picked || remainingMs() <= 0) return;
  if (choice === "SKIP") {
    if (game.role !== "MAIN" || game.kind !== "TURN" || game.skipsLeft <= 0) return;
    if (send(`SKIP|${game.qid}`)) game.picked = "SKIP";
  } else if (send(`ANSWER|${game.qid}|${choice}`)) {
    game.picked = choice;
  }
  render();
}

function onAnswerReply(ok, reason) {
  const game = state.game;
  if (!game) return;
  if (ok) {
    game.message = game.kind === "QUALIFY"
      ? `Đã chọn ${game.picked}. Chờ mọi người trả lời…`
      : `Đã chọn ${game.picked}. Kết quả có khi hết 30 giây.`;
  } else {
    game.message = MESSAGES[reason] || `Server báo lỗi: ${reason}`;
    if (reason !== "TIMEOUT" && reason !== "ALREADY_ANSWERED") game.picked = null;
  }
  render();
}

function onSkipReply(ok, reason) {
  const game = state.game;
  if (!game) return;
  if (ok) {
    game.skipsLeft -= 1;
    game.message = "Bạn đã bỏ qua câu này. Chờ kết quả của người chơi phụ…";
  } else {
    if (reason === "NO_SKIP_LEFT") game.skipsLeft = 0;
    game.picked = null;
    game.message = MESSAGES[reason] || `Server báo lỗi: ${reason}`;
  }
  render();
}

function onTurnResult(fields) {
  const [, correct, status, points] = fields;
  const game = state.game;
  if (!game) return;
  game.correct = correct;
  stopTimer();
  const unchanged = status === "CORRECT" && game.myPoints === Number(points);
  game.myPoints = Number(points);
  game.lastResult = game.message = {
    CORRECT: unchanged
      ? `Chính xác! Không ai trả lời sai nên điểm giữ nguyên ${points}.`
      : `Chính xác! Bạn đang có ${points} điểm.`,
    WRONG: `Sai rồi. Đáp án đúng là ${correct}.`,
    SKIPPED: `Bạn đã bỏ qua. Đáp án đúng là ${correct}, bạn đang có ${points} điểm.`,
  }[status] || `Đáp án đúng là ${correct}.`;
  render();
}

function onEliminated(reason) {
  const game = state.game || (state.game = newGame());
  game.eliminated = true;
  game.message = reason === "TIMEOUT"
    ? "Bạn đã bị loại vì hết giờ. Bạn vẫn theo dõi được bảng điểm đến hết ván."
    : "Bạn đã bị loại vì trả lời sai. Bạn vẫn theo dõi được bảng điểm đến hết ván.";
  render();
}

function onGameOver(fields) {
  const game = state.game || (state.game = newGame());
  game.over = true;
  stopTimer();
  let title, text;
  if (fields[1] === "WINNER") {
    title = fields[2] === state.user ? "Bạn chiến thắng!" : `${fields[2]} chiến thắng`;
    text = `Kết thúc ván với ${fields[3]} điểm.`;
  } else if (fields[1] === "NO_WINNER") {
    title = "Không có người thắng";
    text = "Người chơi chính trả lời sai và không người chơi phụ nào đúng.";
  } else {
    title = "Ván bị huỷ";
    text = "Không ai trả lời đúng sau ba câu hỏi vòng loại.";
  }
  $("result-title").textContent = title;
  $("result-text").textContent = text + " Chủ phòng có thể bắt đầu ván mới.";
  if (!$("result").open) $("result").showModal();
  render();
}

/* ---------- Đồng hồ ---------- */

function remainingMs() {
  return state.game && state.game.deadline ? Math.max(0, state.game.deadline - performance.now()) : 0;
}

function startTimer() {
  stopTimer();
  state.timer = setInterval(tick, 200);
  tick();
}

function stopTimer() {
  clearInterval(state.timer);
  state.timer = null;
  $("lamps").dataset.done = "true";
}

function tick() {
  const game = state.game;
  if (!game) return;
  const left = remainingMs();
  const seconds = Math.ceil(left / 1000);
  $("clock").textContent = String(seconds);
  $("clock").dataset.low = String(seconds <= 5);
  const lit = Math.ceil((left / (game.secs * 1000)) * LAMP_COUNT);
  $("lamps").dataset.done = "false";
  [...$("lamps").children].forEach((lamp, i) => lamp.classList.toggle("on", i < lit));
  if (left <= 0) {
    stopTimer();
    if (!game.picked && !game.eliminated && game.correct === null) {
      game.message = "Hết giờ. Chờ server công bố kết quả…";
      render();
    }
  }
}

/* ---------- Vẽ giao diện ---------- */

function render() {
  const game = state.game;
  const playing = Boolean(state.user && game && !game.over && game.qid);
  $("screen-auth").hidden = Boolean(state.user);
  $("screen-lobby").hidden = !state.user || playing;
  $("screen-game").hidden = !playing;
  $("me").hidden = $("logout").hidden = !state.user;
  $("me").textContent = state.user || "";
  renderAuth();
  renderLobby();
  if (playing) renderGame(game);
  renderSide();
}

function renderAuth() {
  const register = state.mode === "register";
  $("tab-login").setAttribute("aria-selected", String(!register));
  $("tab-register").setAttribute("aria-selected", String(register));
  $("auth-submit").textContent = register ? "Tạo tài khoản" : "Đăng nhập";
  $("auth-submit").disabled = Boolean(state.credentials);
  $("password").autocomplete = register ? "new-password" : "current-password";
}

function renderLobby() {
  const finished = state.game && state.game.over;
  $("join").hidden = state.inRoom;
  $("start").hidden = $("leave").hidden = !state.inRoom;
  $("start").textContent = finished ? "Bắt đầu ván mới" : "Bắt đầu ván";
  $("lobby-title").textContent = state.inRoom
    ? `Phòng chờ (${state.players.length} người)`
    : `Xin chào, ${state.user || ""}`;
  $("lobby-text").textContent = state.inRoom
    ? "Chờ mọi người vào phòng. Chủ phòng là người vào sớm nhất và bấm Bắt đầu khi có từ 2 người."
    : "Vào phòng để cùng chơi. Mở thêm tab trình duyệt nếu muốn thử nhiều người chơi trên một máy.";
}

function renderGame(game) {
  $("round-kind").textContent = game.kind === "QUALIFY" ? "Vòng loại" : "Lượt chính";
  const role = game.eliminated ? "OUT" : game.role;
  $("role").hidden = !role;
  $("role").dataset.role = role || "";
  $("role").textContent = {
    MAIN: "Bạn là người chơi chính",
    SUB: `Người chơi phụ, người chơi chính là ${game.mainName}`,
    OUT: "Đã bị loại",
  }[role] || "";
  $("question").textContent = game.text;
  const locked = Boolean(game.picked) || game.eliminated || game.correct !== null;
  $("answers").dataset.locked = String(locked);
  document.querySelectorAll(".plaque").forEach((plaque, i) => {
    const choice = plaque.dataset.choice;
    plaque.querySelector("span").textContent = game.options[i] || "";
    plaque.disabled = locked;
    plaque.classList.toggle("picked", game.picked === choice && game.correct !== choice);
    plaque.classList.toggle("correct", game.correct === choice);
    plaque.classList.toggle("wrong", game.correct !== null && game.picked === choice && game.correct !== choice);
  });
  const canSkip = game.role === "MAIN" && game.kind === "TURN" && !game.eliminated;
  $("skip").hidden = !canSkip;
  $("skip").disabled = locked || game.skipsLeft <= 0;
  $("skip").textContent = `Bỏ qua câu này (còn ${game.skipsLeft})`;
  $("status").textContent = game.message || "";
  $("last-result").hidden = !(game.lastResult && game.correct === null);
  $("last-result").textContent = `Câu trước: ${game.lastResult || ""}`;
  $("keys").hidden = locked;
}

const STATUS_LABELS = { ACTIVE: "Đang chơi", ELIMINATED: "Đã bị loại", DISCONNECTED: "Đã rời" };
const STATUS_ORDER = { ACTIVE: 0, ELIMINATED: 1, DISCONNECTED: 2 };

/* Người chơi chính theo ROLE gần nhất; ẩn khi người đó đã bị loại vì
 * người xem đã bị loại không còn nhận ROLE mới. */
function currentMain() {
  const game = state.game;
  if (!game || !game.mainName || game.over) return null;
  const row = state.board.find((entry) => entry.name === game.mainName);
  return row && row.status !== "ACTIVE" ? null : game.mainName;
}

function sortedBoard(main) {
  return [...state.board].sort(
    (a, b) =>
      b.points - a.points ||
      (b.name === main) - (a.name === main) ||
      STATUS_ORDER[a.status] - STATUS_ORDER[b.status] ||
      a.name.localeCompare(b.name)
  );
}

function boardRow(row, rank, main) {
  const item = document.createElement("li");
  item.classList.toggle("me", row.name === state.user);
  item.classList.toggle("main", row.name === main);
  item.classList.toggle("plain", !rank);
  if (row.status) item.dataset.status = row.status;
  if (rank) {
    const place = document.createElement("span");
    place.className = "rank";
    place.textContent = String(rank);
    item.append(place);
  }
  const name = document.createElement("span");
  name.className = "name";
  name.textContent = row.name === state.user ? `${row.name} (bạn)` : row.name;
  const tags = [];
  if (row.name === main) tags.push("Người chơi chính");
  else if (row.status) tags.push(STATUS_LABELS[row.status] || row.status);
  if (tags.length) {
    const small = document.createElement("small");
    small.textContent = tags.join(", ");
    name.append(small);
  }
  item.append(name);
  if (rank) {
    const delta = document.createElement("span");
    delta.className = "delta";
    if (row.delta) {
      delta.dataset.sign = row.delta > 0 ? "up" : "down";
      delta.textContent = row.delta > 0 ? `+${row.delta}` : `−${-row.delta}`;
    }
    const points = document.createElement("span");
    points.className = "points";
    points.textContent = String(row.points);
    item.append(delta, points);
  }
  return item;
}

function renderSide() {
  const showBoard = state.board.length > 0 && Boolean(state.game);
  const main = showBoard ? currentMain() : null;
  $("side-title").textContent = showBoard ? "Bảng điểm" : "Người trong phòng";
  const rows = showBoard ? sortedBoard(main) : state.players.map((name) => ({ name }));
  $("board").replaceChildren(
    ...rows.map((row, index) => boardRow(row, showBoard ? index + 1 : 0, main))
  );
  $("board-note").hidden = !showBoard;
  $("board-empty").hidden = rows.length > 0;
  $("board-empty").textContent = state.user ? "Chưa có ai trong phòng." : "Đăng nhập để xem phòng chờ.";
}

/* ---------- Tiện ích ---------- */

let toastTimer = null;
function toast(text, kind = "info") {
  const box = $("toast");
  box.textContent = text;
  box.dataset.kind = kind;
  box.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (box.hidden = true), 4000);
}

function journal(line, direction) {
  const list = $("journal");
  const item = document.createElement("li");
  item.className = direction;
  item.textContent = `${direction === "out" ? "→" : "←"} ${line}`;
  list.append(item);
  while (list.children.length > 300) list.firstChild.remove();
  list.scrollTop = list.scrollHeight;
}

/* ---------- Sự kiện người dùng ---------- */

function bind() {
  for (let i = 0; i < LAMP_COUNT; i++) $("lamps").append(document.createElement("i"));
  $("tab-login").onclick = () => ((state.mode = "login"), render());
  $("tab-register").onclick = () => ((state.mode = "register"), render());
  $("auth-form").onsubmit = (event) => {
    event.preventDefault();
    const user = $("username").value.trim();
    const pass = $("password").value;
    if (!/^[A-Za-z0-9_-]{1,32}$/.test(user)) {
      return toast("Tên gồm 1–32 ký tự: chữ không dấu, số, dấu _ hoặc -.", "error");
    }
    if (!pass || pass.includes("|") || new TextEncoder().encode(pass).length > 128) {
      return toast("Mật khẩu từ 1 đến 128 byte và không chứa dấu |.", "error");
    }
    state.credentials = { user, pass };
    const verb = state.mode === "register" ? "REGISTER" : "LOGIN";
    if (!send(`${verb}|${user}|${pass}`)) state.credentials = null;
    render();
  };
  $("join").onclick = () => send("JOIN");
  $("leave").onclick = () => send("LEAVE");
  $("start").onclick = () => send("START");
  $("logout").onclick = () => send("LOGOUT");
  $("skip").onclick = () => choose("SKIP");
  document.querySelectorAll(".plaque").forEach((plaque) => {
    plaque.onclick = () => choose(plaque.dataset.choice);
  });
  $("result-again").onclick = () => {
    $("result").close();
    send("START");
  };
  $("result-close").onclick = () => $("result").close();
  $("reconnect").onclick = () => {
    $("offline").hidden = true;
    connect();
  };
  document.addEventListener("keydown", (event) => {
    if (event.target.matches("input") || event.ctrlKey || event.metaKey || event.altKey) return;
    if ($("screen-game").hidden) return;
    const key = event.key.toUpperCase();
    const choice = { 1: "A", 2: "B", 3: "C", 4: "D" }[key] || key;
    if ("ABCD".includes(choice) && choice.length === 1) choose(choice);
    if (key === "S") choose("SKIP");
  });
  setInterval(() => state.user && state.connected && send("PING"), 60000);
}

bind();
render();
connect();
