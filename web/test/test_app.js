// web/index.html (비서 관리)을 가짜 서버 API 로 시험한다. API 모양은 relay/geminirelay/web.py 와 같다.
const fs = require("fs");
const path = require("path");
const { JSDOM } = require("jsdom");

const html = fs.readFileSync(path.join(__dirname, "..", "index.html"), "utf8");
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const assert = (cond, msg) => { if (!cond) { console.error("FAIL:", msg); process.exitCode = 1; } else console.log("ok:", msg); };

const SETTINGS = { owner_name: "이원호", owner_title: "대표", company: "", greeting: "", callback_hours: "", transfer_rules: "",
                   extra: "", auto_answer: true, answer_after: 10, ring_through: ["01099998888"] };
const CALLS = [
  { id: "20261203-150000", direction: "in", number: "", task: "", status: "ended", result: "missed", started: "2026-12-03T15:00:00+09:00",
    error: "", transcript: [], notes: [], audio: [] },
  { id: "20261203-101500", direction: "in", number: "01012345678", task: "", status: "ended", result: "ai",
    started: "2026-12-03T10:15:00+09:00", error: "", audio: ["caller", "ai"],
    transcript: [{ who: "AI", text: "안녕하세요 <b>AI</b> 비서입니다" }, { who: "상대", text: "견적 문의요" }],
    notes: [{ name: "김철수", request: "견적 문의", callback_number: "01012345678", urgency: "급함" }] },
];
const requests = [];
let status = { device: { online: true, version: "b9-1", phone: "slc", peer: "1.2.3.4" }, busy: false, call: null,
               server: "https://1-2-3-4.sslip.io", mcp: "https://1-2-3-4.sslip.io/mcp", oauth: true };

const dom = new JSDOM(html.replace(/<script>[\s\S]*?<\/script>/, ""),
                      { runScripts: "outside-only", pretendToBeVisual: true, url: "https://1-2-3-4.sslip.io/#home" });
const win = dom.window;
const $ = (id) => win.document.getElementById(id);
win.fetch = async (url, options = {}) => {
  const body = options.body ? JSON.parse(options.body) : null;
  requests.push({ url, method: options.method || "GET", body });
  const reply = (data, code = 200) => ({ ok: code < 400, status: code, statusText: "", json: async () => data });
  if (url === "api/status") return reply(status);
  if (url === "api/settings" && options.method === "PUT") return reply({ settings: body, preview: `# 역할\n${body.owner_name}` });
  if (url === "api/settings") return reply({ settings: SETTINGS, preview: "# 역할\n이원호 대표님" });
  if (url.startsWith("api/calls?")) return reply(CALLS);
  if (url === "api/calls" && options.method === "POST") {
    return body.number ? reply({ id: "20261203-160000", ...body }) : reply({ error: "전화번호가 올바르지 않습니다" }, 409);
  }
  if (url === "api/device-config") return reply({ server: status.server, key: "the-key-0123456789" });
  if (url === "firmware/manifest.json") return reply({ version: "b9-1" });
  return reply({ error: "없음" }, 404);
};
win.eval(script);

const go = async (hash) => { win.location.hash = hash; await sleep(100); };

(async () => {
  await sleep(100);
  assert($("chip-device").textContent.includes("기기 연결됨") && $("chip-device").className.includes("on"), "기기 연결 상태");
  assert($("chip-phone").textContent === "폰 연결됨", "폰 블루투스 상태 (slc)");
  assert($("page-home").classList.contains("active"), "처음 화면은 전화");

  // 통화 중이면 대화가 실시간으로 보인다
  status = { ...status, call: { ...CALLS[1], status: "active", direction: "out", task: "예약" } };
  await sleep(2100);
  assert($("live-text").textContent.includes("거는 전화 01012345678") && $("live-text").textContent.includes("예약"),
         `지금 통화: ${$("live-text").textContent}`);
  assert(!$("hangup").hidden && $("live-lines").textContent.includes("견적 문의요"), "끊기 버튼과 대화");

  // 전화 걸기
  $("dial-number").value = "021234567";
  $("dial-task").value = "내일 7시 4명 예약";
  $("dial-form").dispatchEvent(new win.Event("submit", { cancelable: true }));
  await sleep(50);
  const dial = requests.find((r) => r.url === "api/calls" && r.method === "POST");
  assert(dial && dial.body.number === "021234567" && dial.body.task === "내일 7시 4명 예약", "번호·용건을 보낸다");
  assert($("dial-msg").className === "ok", `거는 중 표시: ${$("dial-msg").textContent}`);
  $("dial-number").value = "";
  $("dial-form").dispatchEvent(new win.Event("submit", { cancelable: true }));
  await sleep(50);
  assert($("dial-msg").textContent.includes("올바르지") && $("dial-msg").className === "err", "서버 오류를 보여 준다");

  // 통화 기록
  await go("#calls");
  const items = win.document.querySelectorAll("details.call");
  assert(items.length === 2, "통화 기록 2건");
  assert(items[0].textContent.includes("번호 표시 없음") && items[0].textContent.includes("부재중"), "부재중 표시");
  assert(items[1].textContent.includes("김철수 · 견적 문의 · 회신 01012345678 · 급함"), "메모 요약");
  assert(items[1].querySelector(".lines").innerHTML.includes("&lt;b&gt;"), "대화 내용은 글자 그대로 (HTML 로 해석하지 않는다)");
  items[1].open = true;
  items[1].dispatchEvent(new win.Event("toggle"));
  items[0].open = true;
  items[0].dispatchEvent(new win.Event("toggle"));
  const srcs = [...items[1].querySelectorAll("audio")].map((a) => a.getAttribute("src"));
  assert(srcs.join() === "api/calls/20261203-101500/caller.wav,api/calls/20261203-101500/ai.wav", "녹음이 있으면 듣기");
  assert(items[0].querySelectorAll("audio").length === 0, "녹음이 없으면 듣기 없음");

  // 비서 설정
  await go("#settings");
  assert($("owner_name").value === "이원호" && $("answer_after").value === "10", "설정을 불러온다");
  assert($("ring_through").value === "01099998888" && $("auto_answer").checked, "받지 않을 번호, 자동 응답");
  $("owner_name").value = "김대표";
  $("ring_through").value = " 0101111 \n\n0102222\n";
  $("answer_after").value = "5";
  $("auto_answer").checked = false;
  $("settings-form").dispatchEvent(new win.Event("submit", { cancelable: true }));
  await sleep(50);
  const put = requests.find((r) => r.url === "api/settings" && r.method === "PUT").body;
  assert(put.owner_name === "김대표" && put.answer_after === 5 && put.auto_answer === false, "바꾼 설정을 보낸다");
  assert(JSON.stringify(put.ring_through) === '["0101111","0102222"]', "번호는 줄마다, 빈 줄은 뺀다");
  assert($("preview").textContent.includes("김대표") && $("settings-msg").className === "ok", "저장 뒤 지시문 미리보기");

  // 기기·Claude 연결
  await go("#device");
  assert($("cfg-server").value === "https://1-2-3-4.sslip.io" && $("cfg-key").value === "the-key-0123456789", "기기에 넣을 값");
  assert(!$("install-https").hidden && $("install-http").hidden, "HTTPS 면 이 서버의 설치 페이지");
  assert($("device-version").textContent.includes("(최신)"), `펌웨어 버전 비교: ${$("device-version").textContent}`);
  await go("#claude");
  assert($("mcp-url").value === "https://1-2-3-4.sslip.io/mcp", "MCP 주소");
  assert($("claude-code").textContent.includes("--header \"Authorization: Bearer"), "Claude Code 명령");
  assert($("claude-ai-http").hidden, "HTTPS 면 claude.ai 경고 없음");
  process.exit();
})();
