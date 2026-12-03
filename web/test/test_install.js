// web/install.html 의 설정 흐름을 가짜 시리얼 기기(펌웨어 console.c 규칙을 흉내)로 시험한다.
// 서버에서 연 경우(서버 주소·접속 키를 채운다)와 GitHub Pages 에서 연 경우(직접 넣는다) 둘 다.
const fs = require("fs");
const path = require("path");
const { JSDOM } = require("jsdom");

const PAGE_BUILD = "b7-abc1234";
const html = fs.readFileSync(path.join(__dirname, "..", "install.html"), "utf8")
  .replace(/<script type="module"[^>]*><\/script>/, "");
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const assert = (cond, msg) => { if (!cond) { console.error("FAIL:", msg); process.exitCode = 1; } else console.log("ok:", msg); };

// ---- 가짜 기기 ----
function makeDevice(nvs, version) {
  const device = { nvs, rebooted: 0, lines: [], version, emit: null };
  device.handle = (line) => {
    device.lines.push(line);
    const out = (s) => device.emit(s + "\r\n");
    let m;
    if ((m = line.match(/^cfg set (\S+) (.*)$/))) {
      device.nvs[m[1]] = m[2];
      out(`cfg ok ${m[1]}`);
    } else if (line === "cfg show") {
      out(`cfg value wifi_ssid=${device.nvs.wifi_ssid || ""}`);
      out(`cfg value wifi_pass=${device.nvs.wifi_pass ? "(saved)" : ""}`);
      out(`cfg value server=${device.nvs.server || ""}`);
      const k = device.nvs.key || "";
      out(`cfg value key=${k.length > 8 ? k.slice(0, 4) + "..." + k.slice(-4) : k ? "(saved)" : ""}`);
      if (device.version !== undefined) out(`cfg value version=${device.version}`);
      out("cfg end show");
    } else if (line === "cfg reboot") {
      out("cfg ok reboot");
      device.rebooted++;
      setTimeout(() => out(`I (321) main: heap after start: free=1234\r\nCALLBRIDGE READY ${device.version}`), 50);
    } else if (line === "pair") {
      out("cfg ok pair");
    }
  };
  return device;
}

class FakePort {
  constructor(device) {
    let ctrl;
    this.readable = new ReadableStream({ start(c) { ctrl = c; } });
    device.emit = (text) => ctrl.enqueue(new TextEncoder().encode(text));
    let buf = "";
    this.writable = new WritableStream({
      write(chunk) {
        buf += new TextDecoder().decode(chunk);
        let i;
        while ((i = buf.indexOf("\n")) >= 0) { const l = buf.slice(0, i); buf = buf.slice(i + 1); device.handle(l); }
      },
    });
  }
  async open(opts) { this.baud = opts.baudRate; }
  async setSignals(s) { this.signals = s; }
  async close() {}
}

// 페이지 스크립트는 navigator.serial·fetch 를 로드 시점에 쓰므로, 가짜를 심은 뒤 실행한다
function openPage(device, routes) {
  const dom = new JSDOM(html.replace(/<script>[\s\S]*?<\/script>/, ""), { runScripts: "outside-only", pretendToBeVisual: true });
  const win = dom.window;
  const page = { port: null, win, $: (id) => win.document.getElementById(id) };
  Object.defineProperty(win.navigator, "serial", { value: { requestPort: async () => (page.port = new FakePort(device)) } });
  Object.defineProperty(win, "isSecureContext", { value: true });
  win.fetch = async (url) => {
    const body = routes[url];
    return { ok: body !== undefined, statusText: "Not Found", json: async () => body };
  };
  Object.assign(win, { ReadableStream, WritableStream, TextEncoder, TextDecoder });  // jsdom 에 없는 웹 API
  win.eval(script);
  return page;
}

const MANIFEST = { version: PAGE_BUILD, built: "2026-12-03 13:40 KST" };

(async () => {
  // ---- 서버에서 연 경우 ----
  {
    const device = makeDevice({ wifi_ssid: "office", wifi_pass: "pw" }, "b5-0000000");
    const page = openPage(device, {
      "firmware/manifest.json": MANIFEST,
      "api/device-config": { server: "https://1-2-3-4.sslip.io", key: "server-key-0123456789" },
    });
    const { $ } = page;
    await sleep(50);
    assert($("page-build").textContent === PAGE_BUILD && $("page-built").textContent.includes("KST"), "최신 펌웨어 빌드를 보여 준다");
    assert($("server").value === "https://1-2-3-4.sslip.io" && $("key").value === "server-key-0123456789",
           "서버 주소·접속 키를 서버에서 채운다");
    assert(!$("prefilled").hidden && !$("back").hidden, "채웠다고 알리고, 비서 관리로 돌아가는 링크를 보인다");

    $("connect").click();
    await sleep(2200);
    assert(page.port.baud === 115200, "115200 으로 연다");
    assert(page.port.signals.dataTerminalReady === false && page.port.signals.requestToSend === false, "DTR/RTS 를 내린다");
    assert($("wifi_ssid").value === "office", "Wi-Fi 이름을 불러온다");
    assert($("server").value === "https://1-2-3-4.sslip.io", "서버에서 채운 주소를 기기 값으로 덮지 않는다");
    assert(!$("save").disabled, "저장 버튼이 켜진다");
    assert($("device-build").textContent.includes("b5-0000000") && $("device-build").className === "warn",
           `기기 펌웨어가 최신이 아니면 알린다: ${$("device-build").textContent}`);

    device.version = PAGE_BUILD;  // ①로 업데이트했다고 치고, 저장 후 재시작에서 새 버전을 읽는다
    $("save").click();
    await sleep(2500);
    assert(device.nvs.server === "https://1-2-3-4.sslip.io" && device.nvs.key === "server-key-0123456789",
           "서버 주소·접속 키를 기기에 저장");
    assert(device.nvs.wifi_pass === "pw", "비워 둔 Wi-Fi 비밀번호는 그대로");
    assert(device.rebooted === 1, "저장 후 재시작");
    assert($("device-build").textContent.includes("(최신)") && $("device-build").className === "ok",
           `재시작 뒤 새 버전을 읽는다: ${$("device-build").textContent}`);
    assert($("key").placeholder.includes("serv...6789"), `저장된 접속 키는 가려서 보여 준다: ${$("key").placeholder}`);

    $("pair").click();
    await sleep(100);
    assert(device.lines.includes("pair"), "폰 페어링 명령");
  }

  // ---- GitHub Pages 에서 연 경우 (서버 API 없음) ----
  {
    const device = makeDevice({ server: "https://relay.example.com", key: "old-key-abcdefgh" }, undefined);
    const { $ } = openPage(device, { "firmware/manifest.json": MANIFEST });
    await sleep(50);
    assert($("server").value === "" && $("prefilled").hidden && $("back").hidden, "서버 값이 없으면 비워 둔다");
    $("connect").click();
    await sleep(2200);
    assert($("server").value === "https://relay.example.com", "기기에 저장된 서버 주소를 보여 준다");
    assert($("device-build").textContent.includes("이전 펌웨어") && $("device-build").className === "warn",
           `버전을 안 알려 주는 펌웨어는 업데이트를 권한다: ${$("device-build").textContent}`);
    $("wifi_ssid").value = "home";
    $("wifi_pass").value = "secret pw";
    $("save").click();
    await sleep(2500);
    assert(device.nvs.wifi_ssid === "home" && device.nvs.wifi_pass === "secret pw", "Wi-Fi 저장 (빈칸 있는 비밀번호 그대로)");
    assert(device.nvs.key === "old-key-abcdefgh", "비워 둔 접속 키는 그대로");
    assert(!device.lines.some((l) => l.startsWith("cfg set key")), "빈 접속 키는 보내지 않는다");
  }
  process.exit();
})();
