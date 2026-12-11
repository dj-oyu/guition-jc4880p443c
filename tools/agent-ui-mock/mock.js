"use strict";

const device = document.querySelector("#device");
const frame = document.querySelector("#frame");
const scenario = document.querySelector("#scenario");
const status = document.querySelector("#status");
const textMetrics = document.createElement("canvas").getContext("2d");
const replyLineHeight = 26;
const replyLineStep = replyLineHeight + 3;
const keyboardTop = 232;
const backButton = { x: 16, y: 14, width: 50, height: 48 };
const chatLeft = backButton.x + backButton.width + 20;
const splitChatRight = 360;
const fullChatRight = 742;
const chatTop = 28;
const idleChatBottom = 401;
function luaExample(path, output) {
  const source = "print(" + JSON.stringify(output) + ")";
  return { path, output, source, prompt: "Create & run " + path + ".", bytes: source.length + 1 };
}
const luaSamples = {
  lua: luaExample("hello.lua", "Hello from Lua"),
  "lua-wide": luaExample("report.lua",
    "time=12:00:00  device=GUITION-P4  GPIO4=HIGH  GPIO5=LOW  sample=0001  elapsed_ms=12  status=PASS"),
};
const fence = String.fromCharCode(96).repeat(3);
const markdown = [
  "## GPIO の読み取り結果", "", "**GPIO 4** は HIGH でした。",
  "- 入力モードで読み取りました。", "- `print()` で結果を表示できます。", "",
  fence + "lua", 'print("GPIO 4: HIGH")', fence,
  "", "ログのURL例です。",
  "https://example.test/devices/guition-p4/workspace/diagnostics/runs/2026/12/10/gpio/measurements/latest/report.json",
  "", fence + "lua", 'local report = string.format("device=%s pin=%d state=%s elapsed_ms=%d result=%s", "GUITION-P4", 4, "HIGH", 12, "PASS")',
  'print(report)', fence, "",
  "| ピン | 状態 | 確認項目 |",
  "| --- | --- | --- |",
  "| GPIO 4 | HIGH | 入力モードのまま 12 ms 間隔で測定。3 回すべて同じ値を記録しました。 |",
].join("\n");
const replies = {
  normal: "こんにちは。どのような作業を手伝いましょうか？",
  markdown,
  long: Array.from({length: 6}, (_, i) => [
    "## 手順 " + (i + 1),
    "1. 入力を確認します。",
    "2. テスト用の Lua ファイルを書き込みます。",
    "3. 実行結果を確認します。期待した結果が得られなければ入力条件を見直します。",
    "   - 標準出力と終了コードを確認します。",
    "",
  ].join("\n")).join("\n"),
  unconfigured: "Set the model and API key using Settings > PC Setup.",
  auth: "The provider rejected the API key or model.",
  network: "Could not finish the request. Check Wi-Fi, tailnet, and the provider URL.",
};
const systemErrors = new Set(["unconfigured", "auth", "network"]);
const rows = [
  ["1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"],
  ["1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"],
  // Keep the shifted JIS number row. Use the other rows for pairs and related symbols.
  ["!\"#$%&'()", "^~\\|[]{}<>", "-_+=*;:", "/?`,"],
];
const flicks = [
  "あいうえお", "かきくけこ", "さしすせそ", "",
  "たちつてと", "なにぬねの", "はひふへほ", "",
  "まみむめも", "や「ゆ」よ", "らりるれろ", "",
  "", "わをんー〜", "、。？！…", "",
];
// Samples from the SD dictionary. Keep its order and let the keyboard insert katakana and hiragana.
const dictionary = {
  "かな": ["仮名", "哉", "金", "加奈", "佳奈", "香奈", "華奈", "華菜"],
  "かんじ": ["漢字", "幹事", "監事", "感じ", "寛治", "莞爾", "完爾", "完治", "官寺", "換字", "冠辞", "完児"],
  "にほんご": ["日本語"],
  "こう": ["公", "項", "考", "孝", "功", "劫", "甲", "香", "口", "校", "行", "高"],
  "かk": ["書", "掛", "欠", "駆", "賭", "掻", "描", "画", "架", "駈", "懸", "斯"],
};
const marks = [
  "かが", "きぎ", "くぐ", "けげ", "こご", "さざ", "しじ", "すず", "せぜ", "そぞ",
  "ただ", "ちぢ", "つっづ", "てで", "とど", "はばぱ", "ひびぴ", "ふぶぷ", "へべぺ", "ほぼぽ",
  "あぁ", "いぃ", "うぅ", "えぇ", "おぉ", "やゃ", "ゆゅ", "よょ", "わゎ",
];
let state, press;
let sessions = [];
let nextSessionId = 1;
let sessionMenuOpen = false;
const timers = new Set();
const sessionStorageKey = "guition-agent-ui-mock-sessions-v1";

function newSession(id) {
  return {
    id,
    view: "summary", progress: "idle", layout: 0, draft: "", prompt: "",
    reply: "", chatScroll: 0, followReply: false, anchorTurn: false, reading: "", choices: [], selected: 0,
    cursor: 0, okuri: 0, replyIsSystem: true, fileStep: null, fileSample: null, turns: [], runs: [], visibleRun: 0,
    paneOpen: false, animatePane: false,
  };
}

function saveSessions() {
  const saved = sessions.map(session => {
    const { id, draft, prompt, reply, replyIsSystem, turns, fileStep, fileSample,
      runs, visibleRun, paneOpen, chatScroll } = session;
    const interrupted = session.progress !== "idle";
    const completed = runs.filter(run => run.completed);
    return { id, draft, prompt, turns, fileSample, chatScroll,
      reply: interrupted ? "Stopped." : reply, replyIsSystem: interrupted || replyIsSystem,
      fileStep: fileStep === "writing" ? null : fileStep, runs: completed,
      visibleRun: Math.max(0, Math.min(visibleRun, completed.length - 1)),
      paneOpen: paneOpen && completed.length > 0,
    };
  });
  try {
    localStorage.setItem(sessionStorageKey, JSON.stringify({active: state.id, sessions: saved}));
  } catch {
    // File previews can run with local storage disabled.
  }
}

function restoreSessions() {
  try {
    const saved = JSON.parse(localStorage.getItem(sessionStorageKey));
    if (saved?.sessions?.length && saved.sessions.every(session =>
      Number.isInteger(session.id) && Array.isArray(session.turns) && Array.isArray(session.runs))) {
      sessions = saved.sessions.map(session => ({...newSession(session.id), ...session}));
      nextSessionId = Math.max(...sessions.map(session => session.id)) + 1;
      state = sessions.find(session => session.id === saved.active) ?? sessions[0];
    }
  } catch {
    // A fresh mock still works if no saved sessions can be read.
  }
  if (!state) sessions = [state = newSession(nextSessionId++)];
}

function activateSession(session) {
  session.view = "summary";
  state = session;
  press = null;
  sessionMenuOpen = false;
  scenario.value = "normal";
  saveSessions();
}

function reset() {
  for (const timer of timers) clearTimeout(timer);
  timers.clear();
  sessions = [newSession(nextSessionId++)];
  activateSession(sessions[0]);
  draw();
}

function schedule(callback, delay) {
  const timer = setTimeout(() => {
    timers.delete(timer);
    callback();
  }, delay);
  timers.add(timer);
}

function box(tag, x, y, w, h, classes, string = "", parent = device) {
  const part = document.createElement(tag);
  part.className = "part " + classes;
  Object.assign(part.style, {left: x + "px", top: y + "px", width: w + "px", height: h + "px"});
  part.textContent = string;
  parent.append(part);
  return part;
}

function key(x, y, w, h, label, action, classes = "control", parent = device) {
  const button = box("button", x, y, w, h, classes, label, parent);
  button.type = "button";
  if (action) button.addEventListener("click", () => { action(); draw(); });
  return button;
}

function keyboardSwitch(x, y, width, height, toKana) {
  const label = toKana ? "日本語テンキーに切り替え" : "英字キーボードに切り替え";
  const button = key(x, y, width, height, "", () => {
    if (toKana) {
      clearReading();
      state.view = "kana";
    } else {
      commit();
      state.view = "ascii";
    }
  }, "light" + (toKana ? " ascii" : ""));
  button.setAttribute("aria-label", label);
  button.title = label;

  const icon = document.createElement("span");
  icon.className = "keyboard-icon " + (toKana ? "pad" : "full");
  icon.setAttribute("aria-hidden", "true");
  const keys = toKana ? 10 : 11;
  for (let i = 0; i < keys; i++) icon.append(document.createElement("i"));
  button.append(icon);
  return button;
}

function line(x, y, w, h, string, color, classes = "", parent = device) {
  const part = box("div", x, y, w, h, "text " + classes, string, parent);
  part.style.color = color;
  return part;
}

function field(y, width, editing) {
  const part = editing ? box("div", chatLeft, y, width, 39, "text field jp") :
    key(chatLeft, y, width, 39, "", () => openComposer("ascii"), "text field");
  part.setAttribute("aria-label", editing ? "入力内容" : "メッセージを入力");
  const value = document.createElement("span");
  value.className = "value";
  const caret = document.createElement("span");
  caret.className = "caret";
  if (state.view === "kana") {
    const draft = Array.from(state.draft);
    const reading = document.createElement("span");
    reading.className = "reading";
    reading.textContent = state.choices[state.selected] ?? state.reading;
    value.append(draft.slice(0, state.cursor).join(""), reading, caret, draft.slice(state.cursor).join(""));
  } else {
    value.textContent = state.draft || (editing ? "" : "Message");
    if (editing) value.append(caret);
    if (!state.draft && !editing) value.classList.add("field-placeholder");
  }
  part.append(value);
}

function setDraft(value) {
  state.draft = Array.from(value.replace(/[\r\n]/g, " ")).slice(0, 128).join("");
  state.cursor = Array.from(state.draft).length;
}

function openComposer(view) {
  const chat = device.querySelector(".chat-scroll");
  if (state.view === "summary" && chat) {
    state.followReply = chat.scrollHeight - chat.clientHeight - chat.scrollTop <= 2;
  }
  sessionMenuOpen = false;
  state.view = view;
}

function closeComposer() {
  if (state.view === "kana") commit();
  state.view = "summary";
}

function drawBack() {
  const { x, y, width, height } = backButton;
  const button = key(x, y, width, height, "←", () => {
    if (sessionMenuOpen) sessionMenuOpen = false;
    else if (state.view === "summary") state.view = "home";
    else closeComposer();
  }, "control back-float");
  button.setAttribute("aria-label", "戻る");
  button.title = sessionMenuOpen ? "セッション一覧を閉じる" :
    state.view === "summary" ? "ランチャーへ戻る" : "会話へ戻る";
}

function clearReading() {
  state.reading = "";
  state.choices = [];
  state.selected = 0;
  state.okuri = 0;
}

function editDraft(start, end, insertion) {
  const result = Array.from(state.draft);
  result.splice(start, end - start, ...insertion);
  if (result.length > 128) return false;
  state.draft = result.join("");
  state.cursor = start + Array.from(insertion).length;
  return true;
}

function commit(value = state.choices[state.selected] ?? state.reading) {
  if (editDraft(state.cursor, state.cursor, value)) clearReading();
}

function send() {
  if (state.view === "kana") commit();
  if (!state.draft) return;
  if (state.prompt) {
    const { prompt, reply, replyIsSystem, fileStep, fileSample } = state;
    state.turns.push({ prompt, reply, replyIsSystem, fileStep, fileSample });
  }
  state.prompt = state.draft;
  setDraft("");
  state.view = "summary";
  state.progress = "working";
  state.anchorTurn = true;
  const selected = scenario.value;
  scenario.value = "normal";
  const sample = luaSamples[selected];
  state.fileSample = sample;
  state.fileStep = sample ? "writing" : null;
  const session = state;
  if (sample) {
    state.paneOpen = false;
    runLuaSample(session, sample);
  } else {
    const reply = selected === "normal" ? conversationalReply() : replies[selected];
    schedule(() => finishTurn(session, reply, systemErrors.has(selected)), 2350);
  }
  saveSessions();
}

function conversationalReply() {
  const run = state.runs.findLast(run => run.completed);
  if (run && /script|source|code|スクリプト|ソース|コード|中身/i.test(state.prompt)) {
    return ["`" + run.path + "` の内容です。", fence + "lua", run.source, fence].join("\n");
  }
  return state.turns.length ? "続きの依頼を受け取りました。前のやり取りを踏まえて進めます。" : replies.normal;
}

function finishTurn(session, reply, isSystem = false) {
  const stopped = session.progress === "stopping";
  session.reply = stopped ? "Stopped." : reply;
  session.replyIsSystem = stopped || isSystem;
  session.progress = "idle";
  const splitBodyWidth = splitChatRight - chatLeft - 30;
  if (session.paneOpen && !session.replyIsSystem) {
    const replyHeight = markdownRows(reply, splitBodyWidth).reduce((height, row) => height + row.height, 0);
    if (replyHeight > idleChatBottom - chatTop) session.paneOpen = false;
  }
  saveSessions();
  if (state === session || sessionMenuOpen) draw();
}

function runLuaSample(session, sample) {
  const reply = "`" + sample.path + "` を作成し、\n正常に実行しました。";
  schedule(() => {
    session.fileStep = "created";
    if (session.progress === "stopping") {
      finishTurn(session, reply);
      return;
    }
    if (state === session) draw();
    schedule(() => {
      if (session.progress === "stopping") {
        finishTurn(session, reply);
        return;
      }
      const run = { path: sample.path, source: sample.source, completed: false, output: "" };
      session.fileStep = "running";
      session.runs.push(run);
      session.visibleRun = session.runs.length - 1;
      session.paneOpen = true;
      session.animatePane = state === session;
      if (state === session) draw();
      schedule(() => {
        run.completed = true;
        run.output = sample.output;
        finishTurn(session, reply);
      }, 1750);
    }, 750);
  }, 1100);
}

function drawAscii() {
  box("div", 42, keyboardTop - 5, 716, 252, "keyboard-surface");
  const symbolMode = state.layout === 2;
  const rowStarts = [48, 80, 112, symbolMode ? 392 : 144];
  const keyY = row => keyboardTop + row * 49;
  rows[state.layout].forEach((row, y) => Array.from(row).forEach((char, x) =>
    key(rowStarts[y] + x * 64, keyY(y), 60, 45, char, () => setDraft(state.draft + char), "light ascii")));
  key(688, keyY(0), 64, 45, "BS",
    () => setDraft(Array.from(state.draft).slice(0, -1).join("")), "light ascii");
  const shift = key(48, keyY(3), 92, 45, "Shift",
    () => { state.layout = state.layout === 1 ? 0 : 1; },
    "light ascii" + (state.layout === 1 ? " chosen" : ""));
  shift.setAttribute("aria-pressed", String(state.layout === 1));
  const symbols = key(48, keyY(4), 104, 45, "#+=",
    () => { state.layout = state.layout === 2 ? 0 : 2; },
    "light ascii" + (state.layout === 2 ? " chosen" : ""));
  symbols.setAttribute("aria-pressed", String(state.layout === 2));
  key(156, keyY(4), 360, 45, "Space", () => setDraft(state.draft + " "), "light ascii");
  key(520, keyY(4), 60, 45, "@", () => setDraft(state.draft + "@"), "light ascii");
  key(584, keyY(4), 60, 45, ".", () => setDraft(state.draft + "."), "light ascii");
  keyboardSwitch(652, keyY(4), 100, 45, true);
}

function convert() {
  const reading = state.reading;
  const ending = state.okuri ? reading.slice(state.okuri) : "";
  const suffix = Object.entries({
    k: "かきくけこ", g: "がぎぐげご", s: "さしすせそ", z: "ざじずぜぞ",
    t: "たちつてと", d: "だぢづでど", n: "なにぬねの", h: "はひふへほ",
    b: "ばびぶべぼ", p: "ぱぴぷぺぽ", m: "まみむめも", y: "やゆよ",
    r: "らりるれろ", w: "わを", a: "あ", i: "い", u: "う", e: "え", o: "お",
  }).find(([, group]) => ending && group.includes(ending[0]))?.[0] ?? "";
  const entry = state.okuri ? reading.slice(0, state.okuri) + suffix : reading;
  const words = (dictionary[entry] ?? []).map(word => word + ending);
  const katakana = reading.replace(/[ぁ-ゖゝゞ]/g, char => String.fromCharCode(char.charCodeAt(0) + 0x60));
  if (katakana !== reading && !words.includes(katakana)) words.splice(words.length ? 1 : 0, 0, katakana);
  state.choices = [...words, reading];
  state.selected = 0;
}

function kanaAction(cell, direction, hold) {
  const group = flicks[cell];
  if (group) {
    if (state.choices.length) commit();
    if (state.reading.length < 16) {
      state.reading += group[direction];
      if (state.okuri && state.reading.length > state.okuri) convert();
    }
  } else if (cell === 3) {
    if (state.choices.length) {
      state.choices = [];
      state.selected = state.okuri = 0;
    } else if (state.reading) {
      state.reading = state.reading.slice(0, -1);
      state.okuri = 0;
    } else if (hold) {
      editDraft(Math.min(hold.anchor, state.cursor), Math.max(hold.anchor, state.cursor), "");
    } else if (state.cursor) editDraft(state.cursor - 1, state.cursor, "");
  } else if (cell === 7) {
    if (state.choices.length) {
      state.selected = (state.selected + 1) % state.choices.length;
    } else if (state.reading && direction === 2) {
      state.okuri = state.reading.length;
    } else if (state.reading) {
      convert();
    } else if (!hold) editDraft(state.cursor, state.cursor, "　");
  } else if (cell === 11) {
    if (state.reading) commit();
  } else if (cell === 12) {
    const char = state.reading.slice(-1) || Array.from(state.draft)[state.cursor - 1];
    const series = char && marks.find(pair => pair.includes(char));
    if (series && (!state.choices.length || state.okuri)) {
      const marked = series[(series.indexOf(char) + 1) % series.length];
      if (state.reading) {
        state.reading = state.reading.slice(0, -1) + marked;
        if (state.choices.length) convert();
      } else editDraft(state.cursor - 1, state.cursor, marked);
    }
  }
}

function flickDirection(dx, dy, cell) {
  if (cell === 7) return dy <= -28 && -dy > Math.abs(dx) ? 2 : 0;
  if (Math.max(Math.abs(dx), Math.abs(dy)) < 22) return 0;
  return Math.abs(dx) > Math.abs(dy) ? (dx < 0 ? 1 : 3) : (dy < 0 ? 2 : 4);
}

function drawKana() {
  box("div", 208, keyboardTop, 384, 248, "keyboard-surface");
  if (state.choices.length || state.okuri) {
    const title = state.choices.length ?
      "候補 " + (state.selected + 1) + "/" + state.choices.length : "送りがな";
    box("div", 14, keyboardTop, 182, 30, "keyboard-surface");
    line(22, keyboardTop, 166, 30, title, "var(--ink)", "jp");
  }
  const start = Math.floor(state.selected / 4) * 4;
  state.choices.slice(start, start + 4).forEach((choice, i) => {
    const button = key(14, 266 + i * 51, 182, 46, choice, () => commit(choice),
      "light jp" + (start + i === state.selected ? " chosen" : ""));
    Object.assign(button.style, {justifyItems: "start", paddingLeft: "7px"});
  });
  const labels = Array.from(flicks, group => group[0] ?? "");
  Object.assign(labels, {
    3: "BS", 7: state.choices.length ? "次候補" : state.reading ? "変換" : "空白",
    11: "確定", 12: "゛小",
  });
  const keys = labels.slice(0, -1).map((label, cell) =>
    key(211 + cell % 4 * 96, keyboardTop + 2 + Math.floor(cell / 4) * 62, 90, 60, label, null, "light jp"));
  keyboardSwitch(499, keyboardTop + 3 * 62 + 2, 90, 60, false);
  keys.forEach((button, cell) => {
    // Pointer capture keeps a flick attached to the key where it started.
    button.addEventListener("pointerdown", event => {
      if (event.button !== 0 || press) return;
      button.setPointerCapture(event.pointerId);
      press = {x: event.clientX, y: event.clientY, at: performance.now(), anchor: state.cursor, direction: 0};
      button.classList.add("chosen");
      if (flicks[cell]) {
        const col = cell % 4;
        const neighbors = [cell, col ? cell - 1 : -1, cell - 4, col < 3 ? cell + 1 : -1, cell + 4];
        keys.forEach(key => { key.textContent = ""; });
        neighbors.forEach((neighbor, dir) => {
          if (keys[neighbor]) keys[neighbor].textContent = flicks[cell][dir];
        });
        button.setAttribute("aria-label", labels[cell]);
      }
    });
    button.addEventListener("pointermove", event => {
      if (!press || !button.hasPointerCapture(event.pointerId)) return;
      const scale = frame.clientWidth / 800 || 1;
      const dx = (event.clientX - press.x) / scale;
      const dy = (event.clientY - press.y) / scale;
      press.direction = flickDirection(dx, dy, cell);
      if ((cell === 3 || cell === 7) && !state.reading && performance.now() - press.at >= 400) {
        press.hold = true;
        state.cursor = Math.min(Array.from(state.draft).length, Math.max(0, press.anchor + Math.trunc(dx / 12)));
      }
    });
    button.addEventListener("pointerup", event => {
      if (!press) return;
      kanaAction(cell, press.direction, press.hold ? press : null);
      press = null;
      draw();
    });
    button.addEventListener("pointercancel", () => { press = null; draw(); });
    button.addEventListener("click", event => {
      if (event.detail === 0) { kanaAction(cell, 0, null); draw(); }
    });
  });
}

function drawInput(editing, split) {
  const y = editing ? 189 : 417;
  const width = (split ? splitChatRight : fullChatRight) - chatLeft - 100;
  const sendX = chatLeft + width + 12;
  if (!editing) box("div", chatLeft - 8, y - 8, width + 116, 55, "composer-float");
  field(y, width, editing);
  const sendButton = key(sendX, y, 88, 39, "Send", send, "control send");
  sendButton.disabled = !state.draft && !state.reading;

  if (!editing) return;
  if (state.view === "kana") {
    drawKana();
  } else {
    drawAscii();
  }
}

function wrap(text, limit = 684, font = "22px Kana") {
  return text.split("\n").flatMap(paragraph =>
    wrapRuns([{ style: "text", text: paragraph }], limit, () => font)
      .map(row => row.map(run => run.text).join("")));
}

// Render the Markdown elements supported by the device mock as text rows.
const inlineMarkdown = /`([^`]+)`|\*\*([^*]+)\*\*|\*([^*]+)\*/g;
const markdownFonts = {
  code: "17px Consolas, monospace",
  strong: "bold 22px Kana, sans-serif",
  em: "italic 22px Kana, sans-serif",
  heading: "bold 24px Kana, sans-serif",
  text: "22px Kana, sans-serif",
};

function markdownRuns(text) {
  const runs = [];
  let end = 0;
  for (const match of text.matchAll(inlineMarkdown)) {
    if (match.index > end) runs.push({ style: "text", text: text.slice(end, match.index) });
    const [markup, code, strong, em] = match;
    runs.push({ style: code ? "code" : strong ? "strong" : "em", text: code ?? strong ?? em });
    end = match.index + markup.length;
  }
  if (end < text.length) runs.push({ style: "text", text: text.slice(end) });
  return runs;
}

function wrapRuns(runs, width, fontOf) {
  const lines = [];
  let row = [];
  let used = 0;
  function add(style, value, size) {
    const last = row.at(-1);
    if (last?.style === style) last.text += value;
    else row.push({ style, text: value });
    used += size;
  }
  function next() {
    lines.push(row);
    row = [];
    used = 0;
  }
  for (const {style, text} of runs) {
    textMetrics.font = fontOf(style);
    textMetrics.fontKerning = "none";
    const units = style === "code" ? [text] : (text.match(/\s+|[!-~]+|.[、。！？）」』】〉》]*/gu) ?? []);
    const measure = token => textMetrics.measureText(token).width;
    for (const unit of units) {
      const size = measure(unit);
      if (used && used + size > width) next();
      if (!used && /^\s+$/.test(unit)) continue;
      if (size <= width) add(style, unit, size);
      else {
        for (const char of unit) {
          const advance = measure(char);
          if (used && used + advance > width) next();
          add(style, char, advance);
        }
      }
    }
  }
  lines.push(row);
  return lines;
}

function tableCells(source) {
  if (!source || !source.includes("|")) return [];
  return source.trim().replace(/^\||(?<!\\)\|$/g, "").split(/(?<!\\)\|/)
    .map(cell => cell.trim().replace(/\\\|/g, "|"));
}

function markdownRows(text, limit) {
  const rows = [];
  const sourceLines = text.split(/\r?\n/);
  for (let i = 0; i < sourceLines.length; i++) {
    const source = sourceLines[i];
    const delimiter = source.match(/^ {0,3}(`{3,}|~{3,})/);
    if (delimiter) {
      const fence = delimiter[1];
      const lines = [];
      while (++i < sourceLines.length) {
        const end = sourceLines[i].match(/^ {0,3}(`{3,}|~{3,})\s*$/);
        if (end && end[1][0] === fence[0] && end[1].length >= fence.length) break;
        lines.push(sourceLines[i]);
      }
      rows.push({kind: "code-block", lines, height: Math.max(1, lines.length) * 24 + 19});
      continue;
    }
    const headers = tableCells(source);
    const rule = tableCells(sourceLines[i + 1]);
    if (headers.length > 1 && rule.length === headers.length && rule.every(cell => /^:?-{3,}:?$/.test(cell))) {
      const cells = [headers];
      i++;
      while (i + 1 < sourceLines.length) {
        const entry = tableCells(sourceLines[i + 1]);
        if (entry.length !== headers.length) break;
        cells.push(entry);
        i++;
      }
      rows.push({kind: "table", cells, height: cells.length * 30 + 13});
      continue;
    }
    const heading = source.match(/^ {0,3}#{1,6}\s+(.+?)\s*#*$/);
    const list = source.match(/^([ \t]*)([-+*]|\d{1,3}[.)])[ \t]+(.+)$/);
    const quote = source.match(/^ {0,3}>\s?(.*)$/);
    const marker = list ? (/^\d/.test(list[2]) ? list[2] : "•") : "";
    const markerWidth = list ? (marker.length > 1 ? 42 : 26) : quote ? 18 : 0;
    const nesting = list ? Math.floor(list[1].replace(/\t/g, "    ").length / 2) : 0;
    const markerInset = Math.min(nesting * 16, Math.max(0, limit - markerWidth - 80));
    const indent = markerWidth + markerInset;
    const kind = heading ? "heading" : quote ? "quote" : "text";
    const runs = markdownRuns(heading?.[1] ?? list?.[3] ?? quote?.[1] ?? source);
    const lines = wrapRuns(runs, limit - indent,
      style => heading && style !== "code" ? markdownFonts.heading : markdownFonts[style]);
    lines.forEach((runs, index) => {
      rows.push({ runs, kind, marker: index ? "" : marker, indent, markerInset, height: replyLineStep });
    });
  }
  return rows;
}

function drawWideBlock(parent, x, y, width, height, classes, content, label) {
  const shell = box("div", x, y, width, height, "wide-block " + classes, "", parent);
  const scroll = document.createElement("div");
  scroll.className = "wide-scroll";
  scroll.setAttribute("role", "region");
  scroll.setAttribute("aria-label", label);
  scroll.append(content);
  shell.append(scroll);
  function update() {
    shell.classList.toggle("has-more", scroll.scrollLeft + scroll.clientWidth < scroll.scrollWidth - 1);
  }
  update();
  if (scroll.scrollWidth > scroll.clientWidth) scroll.tabIndex = 0;
  scroll.addEventListener("scroll", update);
}

function drawMarkdownRow(chat, row, x, y, width, card = false) {
  if (row.kind === "code-block" || row.kind === "table") {
    let content;
    if (row.kind === "code-block") {
      content = document.createElement("pre");
      content.textContent = row.lines.join("\n");
    } else {
      content = document.createElement("table");
      row.cells.forEach((cells, index) => {
        const tr = content.insertRow();
        for (const cell of cells) {
          const element = document.createElement(index ? "td" : "th");
          if (!index) element.scope = "col";
          element.textContent = cell;
          tr.append(element);
        }
      });
    }
    const code = row.kind === "code-block";
    drawWideBlock(chat, x, y, width, row.height - 4, code ? "md-code" : "md-table",
      content, code ? "コードブロック" : "表");
    return;
  }
  const kind = row.kind === "text" ? "" : " md-" + row.kind;
  const color = row.kind === "text" ? "var(--ink)" : "var(--accent)";
  const node = line(x, y, width, card ? replyLineStep : replyLineHeight, "", color,
    "jp markdown" + (card ? " agent-message" : "") + kind, chat);
  if (row.indent) {
    const marker = document.createElement("span");
    marker.className = "md-marker";
    marker.style.width = row.indent + "px";
    marker.style.paddingLeft = row.markerInset + "px";
    marker.textContent = row.marker;
    node.append(marker);
  }
  const content = document.createElement("span");
  for (const run of row.runs) {
    if (run.style === "text") {
      content.append(run.text);
    } else {
      const element = document.createElement(run.style);
      if (run.style === "code") element.className = "md-code";
      element.textContent = run.text;
      content.append(element);
    }
  }
  node.append(content);
}

function systemStatus() {
  if (state.progress === "working") return "Working...";
  if (state.progress === "stopping") return "Stopping after the current request...";
  return state.replyIsSystem ? state.reply : "";
}

function chatViewport(width) {
  const bottom = state.view !== "summary" ? 178 : state.progress === "idle" ? idleChatBottom : 453;
  const chat = box("section", chatLeft, chatTop, width, bottom - chatTop, "chat-scroll");
  chat.setAttribute("aria-label", "会話");
  chat.tabIndex = 0;
  chat.addEventListener("scroll", () => {
    if (chat.isConnected && chat.scrollTop !== state.chatScroll) {
      state.anchorTurn = false;
      state.chatScroll = chat.scrollTop;
    }
  });
  return chat;
}

function restoreChatScroll(chat, turnTop) {
  if (state.followReply) {
    chat.scrollTop = chat.scrollHeight;
    state.anchorTurn = false;
  } else {
    chat.scrollTop = state.anchorTurn ? turnTop : state.chatScroll;
  }
  state.chatScroll = chat.scrollTop;
  state.followReply = false;
}

function drawStop(chat, y) {
  if (state.view === "summary" && state.progress === "working") {
    key(7, y, 78, 44, "Stop", () => { state.progress = "stopping"; }, "control", chat);
  }
}

function drawSummary() {
  const width = (state.paneOpen ? splitChatRight : fullChatRight) - chatLeft;
  const chat = chatViewport(width);
  let y = 4;
  for (const turn of state.turns) {
    const status = turn.replyIsSystem ? turn.reply : "";
    y = drawTurn(chat, width, y, turn, status) + 20;
  }
  const turnTop = y - 4;
  if (state.prompt) drawStop(chat, drawTurn(chat, width, y, state, systemStatus()) + 8);
  restoreChatScroll(chat, turnTop);
  if (state.paneOpen) drawTerminal();
}

function drawTurn(chat, width, y, turn, status) {
  const append = (value, color, system = false) => {
    const x = system ? 22 : 7;
    const lineWidth = width - x - 13;
    for (const text of wrap(value, lineWidth, system ? "16px Kana" : "22px Kana")) {
      line(x, y, lineWidth, 27, text, color, system ? "system-message" : "jp", chat);
      y += replyLineStep;
    }
  };
  append("You", "var(--muted)");
  append(turn.prompt, "var(--ink)");
  if (turn.fileStep) {
    const writing = turn.fileStep === "writing";
    const {path, bytes} = turn.fileSample;
    append(writing ? "Writing " + path + "…" : "Created " + path + " (" + bytes + " B)",
      writing ? "var(--accent)" : "var(--muted)", true);
  }
  if (status) {
    if (turn !== state || !turn.fileStep || state.progress !== "working") append(status, "var(--muted)", true);
  } else {
    append("Agent", "var(--accent)");
    const card = state.paneOpen;
    const replyWidth = width - (card ? 10 : 20);
    for (const row of markdownRows(turn.reply, replyWidth - (card ? 20 : 0))) {
      drawMarkdownRow(chat, row, card ? 0 : 7, y, replyWidth, card);
      y += row.height;
    }
  }
  return y;
}

function drawTerminal() {
  const run = state.runs[state.visibleRun];
  if (!run) return;
  const classes = "terminal" + (state.animatePane ? " terminal-enter" : "");
  state.animatePane = false;
  const terminal = box("section", 368, chatTop, fullChatRight - 368, state.view === "summary" ? 425 : 194, classes);
  terminal.setAttribute("aria-label", "Lua terminal");
  const output = (y, text, color, classes = "") =>
    line(18, y, 346, 32, text, color, "terminal-output " + classes, terminal);
  output(14, "$ lua " + run.path, "#c6deee");
  if (run.completed) {
    if (run.output) {
      const pre = document.createElement("pre");
      pre.textContent = run.output;
      pre.style.color = "#b8f0c9";
      drawWideBlock(terminal, 18, 56, 346, 43, "terminal-output terminal-result", pre, "Lua の標準出力");
    }
    output(run.output ? 103 : 56, "Exit 0", "#87a6c4", "terminal-exit");
  } else {
    const cursor = box("div", 18, 64, 9, 16, "terminal-cursor", "", terminal);
    cursor.setAttribute("role", "status");
    cursor.setAttribute("aria-label", "Running");
  }
  if (state.runs.length > 1) {
    if (state.visibleRun > 0) {
      key(18, 146, 81, 39, "Older", () => { state.visibleRun--; }, "control chat-action", terminal);
    }
    line(116, 146, 104, 39,
      (state.visibleRun + 1) + " / " + state.runs.length, "#87a6c4", "terminal-output", terminal);
    if (state.visibleRun + 1 < state.runs.length) {
      key(183, 146, 90, 39, "Newer", () => { state.visibleRun++; }, "control chat-action", terminal);
    }
  }
}

function drawPaneToggle() {
  if (!state.runs.length) return;
  const button = key(750, 14, 44, 44, "", () => {
    state.paneOpen = !state.paneOpen;
    state.animatePane = state.paneOpen;
  }, "control pane-toggle");
  button.setAttribute("aria-label", "実行出力");
  button.setAttribute("aria-pressed", String(state.paneOpen));
  button.title = state.paneOpen ? "実行出力を隠す" : "実行出力を表示";
  const icon = document.createElement("span");
  icon.className = "pane-icon";
  icon.setAttribute("aria-hidden", "true");
  button.append(icon);
}

function drawSessionMenu() {
  const scrim = box("div", chatLeft, 0, 800 - chatLeft, 480, "sessions-scrim");
  scrim.addEventListener("click", () => {
    sessionMenuOpen = false;
    draw();
  });
  const panel = box("aside", chatLeft, 14, 322, 438, "sessions");
  panel.id = "session-drawer";
  panel.setAttribute("aria-label", "セッション");
  const create = document.createElement("button");
  create.type = "button";
  create.className = "session-create";
  create.textContent = "＋ 新しいセッション";
  create.addEventListener("click", () => {
    const session = newSession(nextSessionId++);
    sessions.unshift(session);
    activateSession(session);
    draw();
  });
  const list = document.createElement("div");
  list.className = "session-list";
  for (const session of sessions) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = session.turns[0]?.prompt || session.prompt || session.draft || "空のセッション";
    button.title = button.textContent;
    if (session === state) button.setAttribute("aria-current", "true");
    button.addEventListener("click", () => {
      activateSession(session);
      draw();
    });
    list.append(button);
  }
  panel.append(create, list);
}

function drawSessionToggle() {
  const button = key(16, 417, 50, 48, "", () => { sessionMenuOpen = !sessionMenuOpen; },
    "control sessions-toggle");
  button.setAttribute("aria-label", "セッション一覧");
  button.setAttribute("aria-expanded", String(sessionMenuOpen));
  if (sessionMenuOpen) button.setAttribute("aria-controls", "session-drawer");
  const icon = document.createElement("span");
  icon.className = "menu-icon";
  icon.setAttribute("aria-hidden", "true");
  button.append(icon);
}

function drawHome() {
  [
    [48, 66, "Camera", "◉"], [293, 66, "Settings", "☷"], [538, 66, "Zero Wire", "▤"],
    [48, 266, "Agent", ">_"], [293, 266, "Probe", "∿"],
  ].forEach(([x, y, label, icon]) => {
    const action = label === "Agent" ? () => { state.view = "summary"; } : null;
    const tile = key(x, y, 214, 180, label, action, "tile " + label.toLowerCase().replace(" ", "-"));
    const mark = document.createElement("i");
    mark.textContent = icon;
    mark.setAttribute("aria-hidden", "true");
    tile.prepend(mark);
    tile.disabled = !action;
  });
  key(667, 8, 85, 48, "Lock", null, "control lock").disabled = true;
}

function draw() {
  device.replaceChildren();
  device.classList.toggle("launcher", state.view === "home");
  if (state.view === "home") drawHome();
  else {
    drawSummary();
    if (!sessionMenuOpen && state.progress === "idle") {
      drawInput(state.view !== "summary", state.paneOpen);
    }
    if (!sessionMenuOpen) drawPaneToggle();
    else drawSessionMenu();
    if (state.view === "summary") drawSessionToggle();
    drawBack();
  }
  if (state.view === "home") status.textContent = "ホーム";
  else if (state.view === "ascii") status.textContent = "英字入力";
  else if (state.view === "kana") status.textContent = state.choices.length ? "日本語入力 · 変換中" : "日本語入力";
  else if (state.progress === "working") status.textContent = "応答待ち";
  else if (state.progress === "stopping") status.textContent = "停止待ち";
  else status.textContent = state.prompt ? "送信済み" : "Agent 起動直後";
}

document.querySelector("#reset").addEventListener("click", reset);
function loadSample() {
  if (state.progress !== "idle") return;
  const samples = {
    ...Object.fromEntries(Object.entries(luaSamples).map(([name, sample]) => [name, sample.prompt])),
    markdown: "Show the GPIO status as Markdown",
    long: "Give me a detailed walkthrough",
  };
  const followup = state.runs.some(run => run.completed) ? "Show me the script" :
    state.prompt ? "Tell me more" : "Hello";
  setDraft(samples[scenario.value] ?? followup);
  clearReading();
  openComposer("ascii");
  draw();
}
document.querySelector("#sample").addEventListener("click", loadSample);
document.querySelector("#lua-sample").addEventListener("click", () => {
  if (state.progress !== "idle") return;
  scenario.value = "lua";
  loadSample();
});
document.querySelector("#kana-sample").addEventListener("click", () => {
  if (state.progress !== "idle") return;
  openComposer("kana");
  setDraft("");
  clearReading();
  state.reading = "かな";
  convert();
  draw();
});

new ResizeObserver(() => { device.style.transform = "scale(" + frame.clientWidth / 800 + ")"; }).observe(frame);
document.fonts.load("22px Kana", "日本語").then(draw);
restoreSessions();
draw();
