"""기기(ESP32) 상시 연결: GET /v1/device (WebSocket, Authorization: Bearer <접속 키>).

기기는 켜져 있는 동안 늘 붙어 있다. 통화가 없을 때는 상태 이벤트만 오가고, 통화 중에는 음성이 바이너리로 오간다.

기기 → 서버 (글, JSON)
  {"type":"hello","version":"b21-…","phone":"slc"}            연결 직후
  {"type":"phone","state":"slc"|"disconnected"|…}             폰 블루투스 연결 상태 (slc = 통화 제어까지 연결됨)
  {"type":"call","state":"ringing","number":"010…"}           전화가 옴 (번호를 늦게 알면 한 번 더)
  {"type":"call","state":"dialing","ai":true|false}           거는 중 (ai: 서버가 시킨 전화)
  {"type":"call","state":"active","ai":true|false}            통화 연결. ai=true 는 AI 가 말할 준비(음성 연결)까지 된 것,
                                                               ai=false 는 사람이 폰으로 통화한다 (직접 받음, AI 가 넘김)
  {"type":"call","state":"ended"}                             통화 끝
  {"type":"error","message":"…"}                              명령을 처리하지 못함
기기 → 서버 (바이너리)  상대 음성 μ-law 8kHz (AI 통화 중에만, 0.1초씩)

서버 → 기기 (글, JSON)
  {"type":"answer"}                 울리는 전화를 AI 로 받는다
  {"type":"dial","number":"…"}      AI 로 전화를 건다
  {"type":"hangup"}                 받은 AI 음성을 다 내보낸 뒤 끊는다
  {"type":"transfer"}               받은 AI 음성을 다 내보낸 뒤 폰(사람)으로 넘긴다
  {"type":"dtmf","keys":"12#"}      키패드를 누른다
  {"type":"clear"}                  상대가 끼어들었다: 아직 안 내보낸 AI 음성을 버린다
  {"type":"turn_end"}               AI 가 이번 말을 마쳤다: 대기열에 남은 것을 끝까지 내보낸다
서버 → 기기 (바이너리)  AI 음성 μ-law 8kHz
"""

import asyncio
import json
import logging

from starlette.websockets import WebSocket, WebSocketDisconnect

from .auth import bearer_ok

log = logging.getLogger("geminirelay")


class DeviceHub:
    def __init__(self, key: str) -> None:
        self._key = key
        self.manager = None  # CallManager (만든 뒤에 이어 준다)
        self._ws: WebSocket | None = None
        self._queue: asyncio.Queue | None = None
        self.version = ""
        self.phone = ""  # 폰 블루투스 연결 상태 (기기가 알려 준 이름 그대로)
        self.peer = ""

    @property
    def online(self) -> bool:
        return self._ws is not None

    def status(self) -> dict:
        return {"online": self.online, "version": self.version, "phone": self.phone, "peer": self.peer}

    def send(self, payload: dict | bytes) -> bool:
        """보낼 것을 대기열에 넣는다 (넣은 순서대로 간다). 기기가 없으면 False."""
        if self._queue is None:
            return False
        self._queue.put_nowait(payload)
        return True

    async def endpoint(self, ws: WebSocket) -> None:
        if not bearer_ok(self._key, ws.headers.get("authorization")):
            log.warning("%s 기기 접속 키가 맞지 않아 거절", ws.client.host if ws.client else "?")
            await ws.close(code=1008)
            return
        await ws.accept()
        if self._ws is not None:  # 기기가 다시 켜졌는데 예전 연결이 아직 남아 있다
            old = self._ws
            self._drop()
            await old.close()
        queue: asyncio.Queue = asyncio.Queue()
        self._ws, self._queue = ws, queue
        self.peer = ws.client.host if ws.client else "?"
        log.info("%s 기기 연결", self.peer)
        sender = asyncio.create_task(self._sender(ws, queue))
        try:
            while True:
                msg = await ws.receive()
                if msg["type"] == "websocket.disconnect":
                    break
                if msg.get("bytes") is not None:
                    self.manager.on_audio(msg["bytes"])
                elif msg.get("text"):
                    self._on_text(msg["text"])
        except WebSocketDisconnect:
            pass
        finally:
            sender.cancel()
            if self._ws is ws:
                log.info("%s 기기 연결 끊김", self.peer)
                self._drop()

    def _drop(self) -> None:
        self._ws = self._queue = None
        self.phone = ""
        self.manager.on_device_lost()

    def _on_text(self, text: str) -> None:
        try:
            msg = json.loads(text)
        except json.JSONDecodeError:
            return
        if not isinstance(msg, dict):
            return
        kind = msg.get("type")
        if kind == "hello":
            self.version = str(msg.get("version", ""))
            self.phone = str(msg.get("phone", ""))
            log.info("기기 %s, 폰 %s", self.version, self.phone)
        elif kind == "phone":
            self.phone = str(msg.get("state", ""))
            log.info("폰 %s", self.phone)
        else:
            log.info("기기: %s", text)
            self.manager.on_event(msg)

    @staticmethod
    async def _sender(ws: WebSocket, queue: asyncio.Queue) -> None:
        while True:
            payload = await queue.get()
            if isinstance(payload, bytes):
                await ws.send_bytes(payload)
            else:
                await ws.send_text(json.dumps(payload, ensure_ascii=False))
