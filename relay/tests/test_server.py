"""서버를 실제로 띄우고(uvicorn), 펌웨어처럼 말하는 가짜 기기·가짜 Gemini·MCP 클라이언트·웹 요청으로 확인한다 (외부 네트워크 없음).

기기 쪽 메시지는 펌웨어(standalone/main/server_link.c, agent.c)가 보내는 것과 같은 모양이다 (device.py 머리말 참고).
"""

import asyncio
import base64
import contextlib
import hashlib
import json
import secrets
import socket
import threading
import wave
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

import httpx
import httpx2
import numpy as np
import pytest
import uvicorn
from google.genai import types
from mcp import Client
from mcp.client.streamable_http import streamable_http_client
from websockets.asyncio.client import connect
from websockets.exceptions import InvalidStatus

from geminirelay import ulaw, voice, web
from geminirelay.app import Config, create_app
from geminirelay.assistant import Settings, SettingsStore
from geminirelay.calls import GREETING, PICKED_UP

KEY = "test-key-0123456789abcdef"
NUMBER = "01012345678"


class FakeGemini:
    """대본(turn)을 테스트가 그때그때 넣는다. receive() 는 한 턴씩 돌려준다 (SDK 와 같은 방식)."""

    def __init__(self):
        self.turns: asyncio.Queue = asyncio.Queue()
        self.client_content, self.audio, self.tool_responses = [], [], []
        self.connect_args = None
        self.connected = asyncio.Event()
        self.closed = False

    async def send_client_content(self, *, turns, turn_complete=True):
        self.client_content.append(turns.parts[0].text)

    async def send_realtime_input(self, *, audio):
        self.audio.append(audio)

    async def send_tool_response(self, *, function_responses):
        self.tool_responses.extend(function_responses)

    async def receive(self):
        for msg in await self.turns.get():
            yield msg


class FakeClient:
    def __init__(self, gemini: FakeGemini):
        class Live:
            @contextlib.asynccontextmanager
            async def connect(self, *, model, config):
                gemini.connect_args = (model, config)
                gemini.connected.set()
                try:
                    yield gemini
                finally:
                    gemini.closed = True

        class Aio:
            live = Live()

        self.aio = Aio()


def gemini_audio(seconds: float, said: str | None = None):
    pcm = (np.sin(np.arange(int(24000 * seconds)) * 2 * np.pi * 440 / 24000) * 8000).astype("<i2").tobytes()
    return types.LiveServerMessage(server_content=types.LiveServerContent(
        model_turn=types.Content(parts=[types.Part(inline_data=types.Blob(data=pcm, mime_type="audio/pcm;rate=24000"))]),
        output_transcription=types.Transcription(text=said) if said else None))


def turn_complete():
    return types.LiveServerMessage(server_content=types.LiveServerContent(turn_complete=True))


def tool_call(tool: str, call_id: str, **args):
    return types.LiveServerMessage(tool_call=types.LiveServerToolCall(
        function_calls=[types.FunctionCall(id=call_id, name=tool, args=args)]))


def heard(text: str):
    return types.LiveServerMessage(server_content=types.LiveServerContent(input_transcription=types.Transcription(text=text)))


class Server:
    def __init__(self, base: str, gemini: FakeGemini, data_dir, app):
        self.base, self.gemini, self.data_dir, self.app = base, gemini, data_dir, app
        self.ws_url = base.replace("http://", "ws://") + "/v1/device"

    @property
    def manager(self):
        return self.app.state.manager

    def device(self, key: str = KEY):
        return connect(self.ws_url, additional_headers={"Authorization": f"Bearer {key}"})

    def mcp(self, token: str = KEY):
        http = httpx2.AsyncClient(headers={"Authorization": f"Bearer {token}"}, timeout=30)
        return Client(streamable_http_client(f"{self.base}/mcp", http_client=http))

    def record(self, call_id: str) -> dict:
        return json.loads((self.data_dir / "calls" / f"{call_id}.json").read_text(encoding="utf-8"))


@pytest.fixture
def running(tmp_path):
    @contextlib.asynccontextmanager
    async def start(**settings):
        if settings:
            SettingsStore(tmp_path / "settings.json").save(Settings(**settings))
        sock = socket.socket()
        sock.bind(("127.0.0.1", 0))
        base = f"http://127.0.0.1:{sock.getsockname()[1]}"
        gemini = FakeGemini()
        app = create_app(Config(key=KEY, public_url=base, model="gemini-test-live", data_dir=tmp_path), FakeClient(gemini))
        server = uvicorn.Server(uvicorn.Config(app, log_level="warning", lifespan="on"))
        task = asyncio.create_task(server.serve(sockets=[sock]))
        while not server.started:
            await asyncio.sleep(0.01)
        try:
            yield Server(base, gemini, tmp_path, app)
        finally:
            server.should_exit = True
            await task

    return start


async def recv(ws, timeout=3.0):
    raw = await asyncio.wait_for(ws.recv(), timeout)
    return raw if isinstance(raw, bytes) else json.loads(raw)


async def recv_until(ws, kind: str, timeout=3.0) -> tuple[dict, list]:
    """kind JSON 이 올 때까지 받는다. (그 메시지, 그 전에 받은 것들 — 음성은 bytes)"""
    seen = []
    while True:
        msg = await recv(ws, timeout)
        if isinstance(msg, dict) and msg["type"] == kind:
            return msg, seen
        seen.append(msg)


async def hello(ws):
    await ws.send(json.dumps({"type": "hello", "version": "test", "phone": "slc"}))


async def until(cond, timeout=3.0):
    for _ in range(int(timeout / 0.02)):
        if cond():
            return
        await asyncio.sleep(0.02)
    raise AssertionError("시간 안에 조건이 맞지 않았다")


# ---- 기기 연결 ----

def test_device_rejects_wrong_key(running):
    async def go():
        async with running() as srv:
            with pytest.raises(InvalidStatus) as e:
                async with srv.device("wrong-key"):
                    pass
            assert e.value.response.status_code == 403

    asyncio.run(go())


# ---- 받는 전화 ----

def test_incoming_call(running):
    async def go():
        async with running(owner_name="이원호", answer_after=0) as srv, srv.device() as ws:
            g = srv.gemini
            await hello(ws)
            await ws.send(json.dumps({"type": "call", "state": "ringing", "number": ""}))
            await ws.send(json.dumps({"type": "call", "state": "ringing", "number": NUMBER}))  # 번호는 늦게
            assert await recv(ws) == {"type": "answer"}
            await asyncio.wait_for(g.connected.wait(), 3)
            model, config = g.connect_args
            assert model == "gemini-test-live"
            assert "이원호 대표님의 AI 전화 비서" in config.system_instruction
            assert [f.name for f in config.tools[0].function_declarations] == ["end_call", "transfer_to_human", "save_note"]
            vad = config.realtime_input_config.automatic_activity_detection
            assert vad.start_of_speech_sensitivity == types.StartSensitivity.START_SENSITIVITY_LOW  # 맞장구에 안 끊기게

            # 기기: AI 통화 준비 → 첫 인사 요청, 상대 음성은 Gemini 로 (8kHz PCM)
            await ws.send(json.dumps({"type": "call", "state": "active", "ai": True}))
            tone = (np.sin(np.arange(800) / 5) * 6000).astype(np.int16)
            await ws.send(ulaw.encode(tone))
            await until(lambda: g.client_content and g.audio)
            assert g.client_content == [GREETING]
            assert g.audio[0].mime_type == "audio/pcm;rate=8000" and len(g.audio[0].data) == 1600

            # AI 인사 0.5초 → μ-law 8kHz 약 4000 바이트 (0.1초씩) → 이번 말 끝
            await g.turns.put([gemini_audio(0.25, "안녕하세요, "), gemini_audio(0.25, "AI 비서입니다."), turn_complete()])
            _, before = await recv_until(ws, "turn_end")
            assert all(isinstance(m, bytes) for m in before)
            assert 3900 <= sum(map(len, before)) <= 4000
            assert all(len(m) == 800 for m in before[:-1])

            # 상대 말(자막) → 메모 도구 → 끊기
            await g.turns.put([heard("견적 받고 싶어요"), tool_call("save_note", "c1", request="견적", name="김OO")])
            await until(lambda: g.tool_responses)
            assert (g.tool_responses[0].id, g.tool_responses[0].response["ok"]) == ("c1", True)
            await g.turns.put([gemini_audio(0.2, "감사합니다."), tool_call("end_call", "c2")])
            _, before = await recv_until(ws, "hangup")
            assert before and isinstance(before[0], bytes) and before[-1] == {"type": "turn_end"}

            await ws.send(json.dumps({"type": "call", "state": "ended"}))
            await until(lambda: srv.manager.current is None)
            call = srv.manager.store.list()[0]
            assert (call["direction"], call["number"], call["result"], call["status"]) == ("in", NUMBER, "ai", "ended")
            assert [(t["who"], t["text"]) for t in call["transcript"]] == [
                ("AI", "안녕하세요, AI 비서입니다."), ("상대", "견적 받고 싶어요"), ("AI", "감사합니다.")]
            assert call["notes"][0]["request"] == "견적" and call["notes"][0]["name"] == "김OO"
            assert call["audio"] == ["caller", "ai"]
            await until(lambda: g.closed)
            with wave.open(str(srv.data_dir / "calls" / f"{call['id']}_caller.wav")) as w:
                assert (w.getframerate(), w.getnframes()) == (8000, 800)
            with wave.open(str(srv.data_dir / "calls" / f"{call['id']}_ai.wav")) as w:
                assert w.getnframes() >= 5500  # 인사 0.5초 + 마지막 인사 0.2초 (보낸 만큼)

    asyncio.run(go())


def test_human_answers_first(running):
    """벨이 울리는 사이 사람이 폰으로 받으면 AI 는 받지 않는다"""
    async def go():
        async with running(answer_after=1) as srv, srv.device() as ws:
            await hello(ws)
            await ws.send(json.dumps({"type": "call", "state": "ringing", "number": NUMBER}))
            await ws.send(json.dumps({"type": "call", "state": "active", "ai": False}))
            with pytest.raises(TimeoutError):
                await recv(ws, timeout=1.5)  # answer 가 오지 않는다
            await ws.send(json.dumps({"type": "call", "state": "ended"}))
            await until(lambda: srv.manager.current is None)
            assert srv.manager.store.list()[0]["result"] == "human"
            assert srv.gemini.connect_args is None

    asyncio.run(go())


def test_ring_through_number_is_not_answered(running):
    async def go():
        async with running(answer_after=0, ring_through=["010-1234-5678"]) as srv, srv.device() as ws:
            await hello(ws)
            await ws.send(json.dumps({"type": "call", "state": "ringing", "number": NUMBER}))
            with pytest.raises(TimeoutError):
                await recv(ws, timeout=0.5)
            await ws.send(json.dumps({"type": "call", "state": "ended"}))
            await until(lambda: srv.manager.current is None)
            assert srv.manager.store.list()[0]["result"] == "missed"

    asyncio.run(go())


def test_ai_failure_transfers_to_human(running):
    async def go():
        async with running(answer_after=0) as srv, srv.device() as ws:
            await hello(ws)
            await ws.send(json.dumps({"type": "call", "state": "ringing", "number": NUMBER}))
            assert await recv(ws) == {"type": "answer"}
            await ws.send(json.dumps({"type": "call", "state": "active", "ai": True}))
            await srv.gemini.turns.put([])  # 빈 턴 = Gemini 연결이 닫혔다
            assert await recv(ws) == {"type": "transfer"}
            await ws.send(json.dumps({"type": "call", "state": "active", "ai": False}))
            await ws.send(json.dumps({"type": "call", "state": "ended"}))
            await until(lambda: srv.manager.current is None)
            call = srv.manager.store.list()[0]
            assert call["result"] == "failed" and "Gemini" in call["error"]

    asyncio.run(go())


# ---- 거는 전화 (MCP) ----

def test_outgoing_call_via_mcp(running):
    async def go():
        async with running(owner_name="이원호") as srv, srv.device() as ws, srv.mcp() as mcp:
            g = srv.gemini
            await hello(ws)
            tools = {t.name for t in (await mcp.list_tools()).tools}
            assert tools == {"make_call", "get_call", "list_calls", "hang_up", "device_status"}

            res = await mcp.call_tool("make_call", {"number": "02-123-4567", "task": "내일 저녁 7시 4명 예약"})
            assert not res.is_error, res
            call_id = res.structured_content["call_id"]
            assert await recv(ws) == {"type": "dial", "number": "021234567"}
            await asyncio.wait_for(g.connected.wait(), 3)
            prompt = g.connect_args[1].system_instruction
            assert "021234567" in prompt and "내일 저녁 7시 4명 예약" in prompt
            assert [f.name for f in g.connect_args[1].tools[0].function_declarations] == ["end_call", "press_keys", "save_note"]

            busy = await mcp.call_tool("make_call", {"number": "01000000000", "task": "x"})
            assert busy.is_error and "통화 중" in busy.content[0].text

            await ws.send(json.dumps({"type": "call", "state": "dialing", "ai": True}))
            await ws.send(json.dumps({"type": "call", "state": "active", "ai": True}))
            await until(lambda: g.client_content)
            assert g.client_content == [PICKED_UP]

            waiting = asyncio.create_task(mcp.call_tool("get_call", {"call_id": call_id, "wait_seconds": 10}))
            await g.turns.put([tool_call("press_keys", "k1", keys="1#")])
            assert await recv(ws) == {"type": "dtmf", "keys": "1#"}
            await g.turns.put([tool_call("save_note", "n1", request="7시 4명 예약 확정"), tool_call("end_call", "e1")])
            assert (await recv_until(ws, "hangup"))[0] == {"type": "hangup"}
            assert not waiting.done()
            await ws.send(json.dumps({"type": "call", "state": "ended"}))
            got = (await asyncio.wait_for(waiting, 5)).structured_content
            assert (got["id"], got["direction"], got["result"], got["status"]) == (call_id, "out", "ai", "ended")
            assert got["notes"][0]["request"] == "7시 4명 예약 확정"

            listed = (await mcp.call_tool("list_calls", {"direction": "out"})).structured_content["result"]
            assert [c["id"] for c in listed] == [call_id]

    asyncio.run(go())


def test_make_call_needs_device(running):
    async def go():
        async with running() as srv, srv.mcp() as mcp:
            res = await mcp.call_tool("make_call", {"number": NUMBER, "task": "안부"})
            assert res.is_error and "기기" in res.content[0].text

    asyncio.run(go())


def test_dial_that_never_starts_fails(running, monkeypatch):
    from geminirelay import calls
    monkeypatch.setattr(calls, "DIAL_START_S", 0.3)

    async def go():
        async with running() as srv, srv.device() as ws:
            await hello(ws)
            await until(lambda: srv.manager.device.phone == "slc")
            srv.manager.dial(NUMBER, "안부")
            assert (await recv(ws))["type"] == "dial"
            await until(lambda: srv.manager.current is None)
            call = srv.manager.store.list()[0]
            assert call["result"] == "failed" and "걸지 않았" in call["error"]
            assert not srv.manager.busy
            with pytest.raises(TimeoutError):
                await recv(ws, timeout=0.3)  # 폰에 아무것도 시키지 않는다 (사람이 통화 중일 수도 있다)

    asyncio.run(go())


def test_device_refuses_dial(running):
    """기기가 걸기를 거절하면 (사람이 통화 중 등) 기록만 남기고 끝낸다 — 끊기 명령을 보내지 않는다"""
    async def go():
        async with running() as srv, srv.device() as ws:
            await hello(ws)
            await until(lambda: srv.manager.device.phone == "slc")
            srv.manager.dial(NUMBER, "안부")
            assert (await recv(ws))["type"] == "dial"
            await ws.send(json.dumps({"type": "error", "message": "통화 중입니다"}))
            await until(lambda: srv.manager.current is None)
            call = srv.manager.store.list()[0]
            assert call["result"] == "failed" and "통화 중" in call["error"]
            assert not srv.manager.busy
            with pytest.raises(TimeoutError):
                await recv(ws, timeout=0.3)

    asyncio.run(go())


# ---- 웹 페이지 ----

def test_web_login_settings_and_calls(running):
    async def go():
        async with running() as srv, httpx.AsyncClient(base_url=srv.base) as web:
            assert (await web.get("/")).status_code == 200
            for page in ("/install.html", "/login", "/style.css"):
                assert (await web.get(page)).status_code == 200
            assert (await web.get("/api/status")).status_code == 401
            assert (await web.post("/api/login", json={"key": "nope"})).status_code == 401
            assert (await web.post("/api/login", json={"key": KEY})).status_code == 200

            status = (await web.get("/api/status")).json()
            assert status["device"]["online"] is False and status["mcp"] == f"{srv.base}/mcp"

            res = await web.put("/api/settings", json={"owner_name": "이원호", "owner_title": "대표", "answer_after": 5,
                                                       "callback_hours": "평일 10~18시"})
            assert res.status_code == 200
            assert "이원호 대표님" in res.json()["preview"] and "평일 10~18시" in res.json()["preview"]
            assert (await web.put("/api/settings", json={"answer_after": 999})).status_code == 400
            assert SettingsStore(srv.data_dir / "settings.json").current.answer_after == 5

            assert (await web.get("/api/device-config")).json() == {"server": srv.base, "key": KEY}
            assert (await web.post("/api/calls", json={"number": NUMBER, "task": "x"})).status_code == 409  # 기기 없음
            assert (await web.get("/api/calls")).json() == []
            assert (await web.get("/api/calls/../../settings")).status_code == 404

    asyncio.run(go())


def test_firmware_is_passed_through(running, tmp_path, monkeypatch):
    """설치 페이지가 같은 주소에서 펌웨어를 받도록 GitHub Pages 의 firmware/ 를 그대로 넘긴다"""
    pages = tmp_path / "pages"
    (pages / "firmware").mkdir(parents=True)
    (pages / "firmware" / "manifest.json").write_text('{"version": "b42-abc"}')
    (pages / "firmware" / "app.bin").write_bytes(bytes(range(256)) * 4)
    upstream = ThreadingHTTPServer(("127.0.0.1", 0), partial(SimpleHTTPRequestHandler, directory=str(pages)))
    threading.Thread(target=upstream.serve_forever, daemon=True).start()
    monkeypatch.setattr(web, "FIRMWARE_URL", f"http://127.0.0.1:{upstream.server_address[1]}/firmware/")

    async def go():
        async with running() as srv, httpx.AsyncClient(base_url=srv.base) as http:
            assert (await http.get("/firmware/manifest.json")).json() == {"version": "b42-abc"}
            assert (await http.get("/firmware/app.bin")).content == bytes(range(256)) * 4
            assert (await http.get("/firmware/nope.bin")).status_code == 404
            assert (await http.get("/firmware/..%2Fsecret")).status_code == 404

    try:
        asyncio.run(go())
    finally:
        upstream.shutdown()


# ---- Claude 커넥터 (OAuth) ----

def test_oauth_connector_flow(running):
    async def go():
        async with running() as srv, httpx.AsyncClient(base_url=srv.base) as http:
            res = await http.post("/mcp", json={})
            assert res.status_code == 401 and "resource_metadata" in res.headers["www-authenticate"]
            meta = (await http.get("/.well-known/oauth-authorization-server")).json()
            assert meta["issuer"].rstrip("/") == srv.base

            redirect = "https://claude.ai/api/mcp/auth_callback"
            client = (await http.post("/register", json={
                "redirect_uris": [redirect], "client_name": "Claude", "token_endpoint_auth_method": "none",
                "grant_types": ["authorization_code", "refresh_token"], "response_types": ["code"]})).json()
            verifier = secrets.token_urlsafe(48)
            challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b"=").decode()
            res = await http.get("/authorize", params={
                "response_type": "code", "client_id": client["client_id"], "redirect_uri": redirect, "state": "s1",
                "code_challenge": challenge, "code_challenge_method": "S256", "resource": f"{srv.base}/mcp"})
            assert res.status_code == 302
            login = urlsplit(res.headers["location"])
            assert login.path == "/login"
            login_id = parse_qs(login.query)["oauth"][0]
            assert (await http.get("/api/login", params={"oauth": login_id})).json()["oauth_client"] == "Claude"

            assert (await http.post("/api/login", json={"key": "nope", "oauth": login_id})).status_code == 401
            back = (await http.post("/api/login", json={"key": KEY, "oauth": login_id})).json()["redirect"]
            q = parse_qs(urlsplit(back).query)
            assert back.startswith(redirect) and q["state"] == ["s1"]

            token = (await http.post("/token", data={
                "grant_type": "authorization_code", "code": q["code"][0], "redirect_uri": redirect,
                "client_id": client["client_id"], "code_verifier": verifier})).json()
            assert token["token_type"].lower() == "bearer" and token["refresh_token"]

            async with srv.mcp(token["access_token"]) as mcp:
                status = (await mcp.call_tool("device_status", {})).structured_content
                assert status["online"] is False

            fresh = (await http.post("/token", data={
                "grant_type": "refresh_token", "refresh_token": token["refresh_token"],
                "client_id": client["client_id"]})).json()
            assert fresh["access_token"] != token["access_token"]
            res = await http.post("/mcp", json={}, headers={"Authorization": f"Bearer {token['access_token']}"})
            assert res.status_code == 401  # 갱신하면 예전 토큰은 버린다

    asyncio.run(go())


# ---- AI 음성 흐름 제어 ----

async def start_ai_call(srv, ws):
    await hello(ws)
    await ws.send(json.dumps({"type": "call", "state": "ringing", "number": NUMBER}))
    assert await recv(ws) == {"type": "answer"}
    await ws.send(json.dumps({"type": "call", "state": "active", "ai": True}))
    await asyncio.wait_for(srv.gemini.connected.wait(), 3)


def test_paces_ai_audio(running, monkeypatch):
    """Gemini 가 1초 분량을 한꺼번에 줘도 기기에는 실시간 속도로 (AUDIO_LEAD_S 만큼만 앞서) 간다"""
    monkeypatch.setattr(voice, "AUDIO_LEAD_S", 0.2)

    async def go():
        loop = asyncio.get_running_loop()
        async with running(answer_after=0) as srv, srv.device() as ws:
            await start_ai_call(srv, ws)
            await srv.gemini.turns.put([gemini_audio(1.0, "네"), turn_complete()])
            arrivals = []
            while True:
                msg = await recv(ws)
                if isinstance(msg, bytes):
                    arrivals.append(loop.time())
                elif msg["type"] == "turn_end":
                    break
            assert len(arrivals) >= 9                      # 0.1초 조각 약 10개
            assert arrivals[2] - arrivals[0] < 0.1         # 앞선 0.2초 + 첫 조각은 바로
            assert 0.6 <= arrivals[-1] - arrivals[0] < 1.5  # 나머지는 0.1초마다 → 마지막은 약 0.7초 뒤

    asyncio.run(go())


def test_interrupt_drops_unsent_audio(running, monkeypatch):
    """상대가 끼어들면 아직 안 보낸 AI 음성은 버리고, clear 는 바로 간다"""
    monkeypatch.setattr(voice, "AUDIO_LEAD_S", 0.2)

    async def go():
        loop = asyncio.get_running_loop()
        async with running(answer_after=0) as srv, srv.device() as ws:
            await start_ai_call(srv, ws)
            await srv.gemini.turns.put([gemini_audio(2.0, "길게 설명드리면")])  # 2초 = 0.1초 조각 20개
            first = await recv(ws)
            assert isinstance(first, bytes)
            await asyncio.sleep(0.3)
            t = loop.time()
            await srv.gemini.turns.put([types.LiveServerMessage(server_content=types.LiveServerContent(interrupted=True))])
            _, before = await recv_until(ws, "clear")
            assert loop.time() - t < 0.3
            sent = 1 + len(before)
            assert sent <= 10
            await ws.send(json.dumps({"type": "call", "state": "ended"}))
            await until(lambda: srv.manager.current is None and srv.gemini.closed)
            call = srv.manager.store.list()[0]
            with wave.open(str(srv.data_dir / "calls" / f"{call['id']}_ai.wav")) as w:
                assert w.getnframes() == sent * 800  # 녹음도 기기로 실제 보낸 만큼만
            assert call["transcript"][-1] == {**call["transcript"][-1], "who": "AI", "text": "길게 설명드리면 …(끊김)"}

    asyncio.run(go())
