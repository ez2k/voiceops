"""통화 하나의 AI 음성 대화 (Gemini Live).

기기에서 온 상대 음성(μ-law 8kHz)을 Gemini 에 넣고, Gemini 음성(24kHz)을 μ-law 8kHz 로 바꿔 기기로 보낸다.
도구(끊기·연결·메모·키 누르기)는 여기서 처리한다 — 기기는 hangup/transfer/dtmf 명령만 받는다.

AI 음성은 Gemini 가 실시간보다 훨씬 빨리 만들지만, 실시간 속도로(AUDIO_LEAD_S 만큼만 앞서) 나눠 보낸다.
한꺼번에 쏟으면 통화 중 블루투스와 나눠 쓰느라 좁아진 기기 Wi-Fi 에 몰려 TCP 가 수 초씩 멈춘다.
ESP32 음성 비서 서버(xiaozhi-esp32-server)의 흐름 제어와 같은 방식이다: 처음 조금은 바로, 나머지는 재생 시각에 맞춰.
"""

import asyncio
import logging
import wave
from pathlib import Path

import numpy as np
import soxr
from google import genai
from google.genai import types

from . import ulaw

log = logging.getLogger("geminirelay")

CALL_RATE = 8000         # 통화 음성 (μ-law 8kHz)
GEMINI_OUT_RATE = 24000  # Gemini 음성 출력은 항상 24kHz
CHUNK_BYTES = 800        # AI 음성을 0.1초씩 묶어 보낸다
AUDIO_LEAD_S = 1.0       # 기기가 내보내는 것보다 최대 이만큼만 앞서 보낸다 (기기 대기열보다 작게)
DTMF_KEYS = set("0123456789*#")
# 상대가 말하면 AI 는 말을 멈춘다 (Gemini 의 음성 감지). 전화 음성은 잡음이 많고 "네", "음" 같은 맞장구가 잦아
# 기본값으로는 AI 가 말하다 자주 끊겼다 → 말이 시작됐다고 보는 기준을 낮은 민감도로, 짧은 소리는 끼어들기로 보지 않게.
# prefix_padding_ms 는 문서마다 뜻이 다르게 적혀 있다 ("감지 전 앞부분 포함" / "말로 확정하기 전 필요한 길이"):
# 어느 뜻이든 해가 없는 값으로 둔다.
SPEECH_DETECTION = types.AutomaticActivityDetection(
    start_of_speech_sensitivity=types.StartSensitivity.START_SENSITIVITY_LOW,
    prefix_padding_ms=300,
)

_STOP = object()


class Voice:
    """
    client       genai.Client (테스트에서 가짜로 바꿔 끼운다)
    send         기기로 보내기: dict(JSON 명령) 또는 bytes(AI 음성)
    call         통화 기록 (add_line, add_note, audio_path)
    """

    def __init__(self, client: genai.Client, model: str, instructions: str, tools: list[dict], send, call,
                 record: bool = True) -> None:
        self._client = client
        self._model = model
        self._instructions = instructions
        self._tools = tools
        self._send = send
        self._call = call
        self._record = record
        self._in: asyncio.Queue = asyncio.Queue()   # Gemini 로: bytes(상대 음성) 또는 str(글로 주는 한 턴)
        self._out: asyncio.Queue = asyncio.Queue()  # 기기로: (세대, dict 또는 bytes), 끝은 _STOP
        self._gen = 0                                # 상대가 끼어들 때마다 +1: 이전 세대의 안 보낸 음성은 버린다
        self._heard = ""
        self._said = ""
        self._down: soxr.ResampleStream | None = None
        self._chunk = bytearray()
        self._wav: dict[str, wave.Wave_write] = {}
        self.transferred = ""                        # transfer_to_human 이유 (넘겼으면)

    # ---- 바깥에서 부르는 것 ----

    def feed(self, audio: bytes) -> None:
        """기기에서 온 상대 음성"""
        self._in.put_nowait(audio)

    def begin(self, text: str) -> None:
        """대화를 시작한다 (전화가 연결되었다는 안내를 한 턴으로)"""
        self._in.put_nowait(text)

    async def run(self) -> None:
        """Gemini 세션이 끝나거나(끊기·연결 도구) 실패할 때까지. 실패는 예외로 올린다."""
        try:
            async with self._client.aio.live.connect(model=self._model, config=self._config()) as gemini:
                log.info("Gemini 세션 시작 (%s)", self._model)
                tasks = [asyncio.create_task(self._to_gemini(gemini)), asyncio.create_task(self._from_gemini(gemini)),
                         asyncio.create_task(self._to_device())]
                try:
                    done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
                finally:
                    for task in tasks:
                        task.cancel()
                    await asyncio.gather(*tasks, return_exceptions=True)
                for task in done:
                    if not task.cancelled() and task.exception() is not None:
                        raise task.exception()
        finally:
            self._flush_heard()
            self._flush_said()
            for w in self._wav.values():
                w.close()

    # ---- Gemini 설정 ----

    def _config(self) -> types.LiveConnectConfig:
        declarations = [types.FunctionDeclaration(name=t["name"], description=t["description"],
                                                  parameters_json_schema=t["parameters"]) for t in self._tools]
        return types.LiveConnectConfig(
            response_modalities=[types.Modality.AUDIO],
            system_instruction=self._instructions,
            tools=[types.Tool(function_declarations=declarations)],
            input_audio_transcription=types.AudioTranscriptionConfig(),
            output_audio_transcription=types.AudioTranscriptionConfig(),
            realtime_input_config=types.RealtimeInputConfig(automatic_activity_detection=SPEECH_DETECTION),
        )

    # ---- 기기 → Gemini ----

    async def _to_gemini(self, gemini) -> None:
        while True:
            item = await self._in.get()
            if isinstance(item, str):
                await gemini.send_client_content(turns=types.Content(role="user", parts=[types.Part(text=item)]),
                                                 turn_complete=True)
                continue
            pcm = ulaw.decode(item)
            self._write_wav("caller", pcm)
            await gemini.send_realtime_input(audio=types.Blob(data=pcm.astype("<i2").tobytes(),
                                                              mime_type=f"audio/pcm;rate={CALL_RATE}"))

    # ---- Gemini → 기기 ----

    async def _from_gemini(self, gemini) -> None:
        while True:
            got_any = False
            async for msg in gemini.receive():  # 모델 한 턴이 끝나면 반복이 끝난다
                got_any = True
                await self._handle(gemini, msg)
            if not got_any:
                raise ConnectionError("Gemini 세션이 닫혔습니다")

    async def _handle(self, gemini, msg: types.LiveServerMessage) -> None:
        if msg.data:
            if self._down is None:  # 새 대답
                self._flush_heard()
                self._down = soxr.ResampleStream(GEMINI_OUT_RATE, CALL_RATE, 1, dtype="int16")
            self._queue_audio(self._down.resample_chunk(np.frombuffer(msg.data, dtype="<i2")))

        sc = msg.server_content
        if sc is not None:
            if sc.input_transcription and sc.input_transcription.text:
                self._heard += sc.input_transcription.text
            if sc.output_transcription and sc.output_transcription.text:
                self._said += sc.output_transcription.text
            if sc.interrupted:  # 상대가 끼어들었다: 안 보낸 음성은 버리고 기기 대기열도 비운다
                log.info("%s 상대가 말해서 AI 가 말을 멈춤", self._call.id)
                self._gen += 1
                self._down = None
                self._chunk.clear()
                self._flush_said(cut=True)
                self._out.put_nowait((self._gen, {"type": "clear"}))
            elif sc.turn_complete:
                self._end_turn()

        if msg.tool_call and msg.tool_call.function_calls:
            responses = []
            for fc in msg.tool_call.function_calls:
                result = self._tool(fc.name or "", dict(fc.args or {}))
                responses.append(types.FunctionResponse(id=fc.id, name=fc.name, response=result))
            await gemini.send_tool_response(function_responses=responses)

        if msg.go_away is not None:
            log.warning("Gemini 세션 종료 예고: %s 남음", msg.go_away.time_left)

    def _end_turn(self) -> None:
        if self._down is not None:
            self._queue_audio(self._down.resample_chunk(np.zeros(0, dtype="<i2"), last=True), flush=True)
            self._down = None
            self._out.put_nowait((self._gen, {"type": "turn_end"}))  # 기기: 대기열 끝까지 내보낸다
        self._flush_said()
        self._flush_heard()

    def _queue_audio(self, pcm8k: np.ndarray, flush: bool = False) -> None:
        self._chunk += ulaw.encode(pcm8k) if pcm8k.size else b""
        while len(self._chunk) >= CHUNK_BYTES or (flush and self._chunk):
            self._out.put_nowait((self._gen, bytes(self._chunk[:CHUNK_BYTES])))
            del self._chunk[:CHUNK_BYTES]

    def _tool(self, name: str, args: dict) -> dict:
        log.info("AI 도구: %s %s", name, args)
        if name == "save_note":
            self._call.add_note(args)
            return {"ok": True, "message": "메모를 남겼습니다"}
        if name == "press_keys":
            keys = "".join(c for c in str(args.get("keys", "")) if c in DTMF_KEYS)
            if not keys:
                return {"ok": False, "message": "누를 키가 없습니다 (0-9, *, #)"}
            self._out.put_nowait((self._gen, {"type": "dtmf", "keys": keys}))
            return {"ok": True}
        if name in ("end_call", "transfer_to_human"):
            self._end_turn()  # 마지막 인사를 다 보낸 뒤에
            if name == "transfer_to_human":
                self.transferred = str(args.get("reason", "")) or "연결 요청"
                self._call.add_line("메모", f"대표님께 연결: {self.transferred}")
            self._out.put_nowait((self._gen, {"type": "hangup" if name == "end_call" else "transfer"}))
            self._out.put_nowait(_STOP)
            return {"ok": True}
        return {"ok": False, "message": f"없는 도구: {name}"}

    async def _to_device(self) -> None:
        """기기로 보내는 유일한 곳. AI 음성은 기기가 내보낼 시각보다 AUDIO_LEAD_S 이상 앞서지 않게 기다렸다 보낸다."""
        loop = asyncio.get_running_loop()
        play_end = loop.time()  # 지금까지 보낸 AI 음성을 기기가 다 내보내는 시각 (추정)
        while (item := await self._out.get()) is not _STOP:
            gen, payload = item
            if isinstance(payload, bytes):
                if gen != self._gen:
                    continue
                wait = play_end - AUDIO_LEAD_S - loop.time()
                if wait > 0:
                    await asyncio.sleep(wait)
                    if gen != self._gen:
                        continue
                play_end = max(play_end, loop.time()) + len(payload) / CALL_RATE
                self._write_wav("ai", ulaw.decode(payload))  # 기기가 받는 그대로 (μ-law 를 다시 푼 소리)
            elif payload["type"] == "clear":
                play_end = loop.time()  # 기기는 남은 AI 음성을 버린다
            self._send(payload)

    # ---- 기록 ----

    def _flush_heard(self) -> None:
        if self._heard.strip():
            self._call.add_line("상대", self._heard.strip())
        self._heard = ""

    def _flush_said(self, cut: bool = False) -> None:
        """cut: 상대가 끼어들어 말을 멈췄다 — 통화 기록에서 어디서 끊겼는지 보이게"""
        if self._said.strip():
            self._call.add_line("AI", self._said.strip() + (" …(끊김)" if cut else ""))
        self._said = ""

    def _write_wav(self, kind: str, pcm: np.ndarray) -> None:
        """통화 녹음 (8kHz 16bit). 상대 소리와 AI 소리를 따로 남긴다 — 어느 쪽이 이상한지 들어 보고 가린다."""
        if not self._record or pcm.size == 0:
            return
        w = self._wav.get(kind)
        if w is None:
            path: Path = self._call.audio_path(kind)
            path.parent.mkdir(parents=True, exist_ok=True)
            w = wave.open(str(path), "wb")
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(CALL_RATE)
            self._wav[kind] = w
        w.writeframes(pcm.astype("<i2").tobytes())

