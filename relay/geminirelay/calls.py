"""통화 관리: 기기 이벤트로 통화 상태를 따라가고, 받을지·걸지 정하고, 통화마다 기록을 남긴다.

기록은 data_dir/calls/<id>.json (대화·메모·결과), 녹음은 <id>_caller.wav·<id>_ai.wav.

받는 전화   기기 ringing → (설정한 초만큼 기다렸다가) answer 명령 + AI 세션 열기
            → 기기 active(ai) → 첫 인사 → … → 기기 ended
            그 사이 사람이 폰으로 받으면 기기 active(사람) → AI 세션을 닫는다
거는 전화   dial(번호, 용건) → dial 명령 + AI 세션 열기 → 기기 active(ai) → 인사·용건 → … → 기기 ended
"""

import asyncio
import json
import logging
import re
from datetime import datetime
from pathlib import Path

from .assistant import INCOMING_TOOLS, OUTGOING_TOOLS, SettingsStore, incoming_prompt, outgoing_prompt
from .voice import Voice

log = logging.getLogger("geminirelay")

GREETING = "(전화가 연결되었습니다. 지금 첫 인사를 하세요.)"
PICKED_UP = "(상대가 전화를 받았습니다. 지금 인사하고 용건을 말하세요.)"
DIAL_START_S = 20  # dial 명령 뒤 이 안에 폰이 걸기 시작하지 않으면 실패로 본다

# 결과: ai(AI 가 통화를 마침) transferred(대표님께 넘김) human(사람이 폰으로 받음/걸음) missed(아무도 안 받음)
#       no_answer(건 전화를 상대가 안 받음) failed(오류)


class CallError(Exception):
    """전화를 걸 수 없을 때 (기기 꺼짐, 통화 중 등) — 메시지를 그대로 사용자에게 보여 준다"""


def _now() -> str:
    return datetime.now().astimezone().isoformat(timespec="seconds")


class CallStore:
    def __init__(self, folder: Path) -> None:
        self.folder = folder

    def new_id(self) -> str:
        base = f"{datetime.now():%Y%m%d-%H%M%S}"
        cid, n = base, 1
        while (self.folder / f"{cid}.json").exists():
            n += 1
            cid = f"{base}-{n}"
        return cid

    def save(self, data: dict) -> None:
        self.folder.mkdir(parents=True, exist_ok=True)
        tmp = self.folder / f"{data['id']}.tmp"
        tmp.write_text(json.dumps(data, ensure_ascii=False, indent=1), encoding="utf-8")
        tmp.replace(self.folder / f"{data['id']}.json")

    def get(self, call_id: str) -> dict | None:
        if not re.fullmatch(r"[0-9-]+", call_id):
            return None
        path = self.folder / f"{call_id}.json"
        return self._load(path) if path.exists() else None

    def list(self, limit: int = 50) -> list[dict]:
        paths = sorted(self.folder.glob("*.json"), reverse=True)[:limit] if self.folder.exists() else []
        return [self._load(p) for p in paths]

    def _load(self, path: Path) -> dict:
        data = json.loads(path.read_text(encoding="utf-8"))
        data["audio"] = [k for k in ("caller", "ai") if (self.folder / f"{data['id']}_{k}.wav").exists()]  # 녹음
        return data

    def audio(self, call_id: str, kind: str) -> Path | None:
        if not re.fullmatch(r"[0-9-]+", call_id) or kind not in ("caller", "ai"):
            return None
        path = self.folder / f"{call_id}_{kind}.wav"
        return path if path.exists() else None


class Call:
    """진행 중인 통화 하나. Voice 가 대화·메모를 여기에 남긴다."""

    def __init__(self, store: CallStore, direction: str, number: str, task: str = "") -> None:
        self._store = store
        self.data = {"id": store.new_id(), "direction": direction, "number": number, "task": task,
                     "status": "ringing" if direction == "in" else "dialing", "result": "",
                     "started": _now(), "answered": "", "ended": "", "error": "", "transcript": [], "notes": []}
        self.voice: Voice | None = None
        self.voice_task: asyncio.Task | None = None
        self.timer: asyncio.Task | None = None  # 받을 때까지 기다리기 / 걸기가 시작되는지 지켜보기
        self.phone_dialing = False  # 폰이 거는 중이라고 기기가 알렸다
        self.ai_answered = False    # 기기가 AI 통화로 연결했다 (active, ai)
        self.done = asyncio.Event()
        self.save()

    @property
    def id(self) -> str:
        return self.data["id"]

    def save(self) -> None:
        self._store.save(self.data)

    def add_line(self, who: str, text: str) -> None:
        self.data["transcript"].append({"time": _now(), "who": who, "text": text})
        log.info("%s %s: %s", self.id, who, text)
        self.save()

    def add_note(self, note: dict) -> None:
        self.data["notes"].append({"time": _now(), **{k: str(v) for k, v in note.items()}})
        self.save()

    def audio_path(self, kind: str) -> Path:
        return self._store.folder / f"{self.id}_{kind}.wav"


class CallManager:
    """
    device   DeviceHub (send, online, phone)
    client   genai.Client
    """

    def __init__(self, store: CallStore, settings: SettingsStore, device, client, model: str, record: bool = True):
        self.store = store
        self.settings = settings
        self.device = device
        self._client = client
        self._model = model
        self._record = record
        self.current: Call | None = None
        self.busy = False  # 폰이 통화 중 (사람이 건 전화 포함)

    # ---- 기기 이벤트 ----

    def on_event(self, msg: dict) -> None:
        kind = msg.get("type")
        if kind == "call":
            self._on_call(str(msg.get("state", "")), str(msg.get("number", "")), bool(msg.get("ai")))
        elif kind == "error" and self.current is not None and not self.current.data["result"]:
            # 받기·걸기 명령을 폰이 받아들이지 않았다. 받는 전화는 폰에서 계속 울리고(사람이 받는다), 걸기는 끝.
            call = self.current
            call.data.update(result="failed", error=f"기기: {msg.get('message', '')}")
            call.save()
            self._stop_voice(call)
            if call.data["direction"] == "out" and not call.phone_dialing:
                self.busy = False  # 모른다: 사람이 통화 중이면 다음 걸기도 기기가 거절한다
                self._finish(call)

    def on_audio(self, data: bytes) -> None:
        if self.current is not None and self.current.voice is not None:
            self.current.voice.feed(data)

    def on_device_lost(self) -> None:
        self.busy = False
        if self.current is not None:
            if not self.current.data["result"]:
                self.current.data["result"] = "failed"
                self.current.data["error"] = "기기 연결이 끊겼습니다"
            self._finish(self.current)

    def _on_call(self, state: str, number: str, ai: bool) -> None:
        call = self.current
        if state == "ringing":
            self.busy = True
            if call is None:
                call = self.current = Call(self.store, "in", number)
                log.info("%s 전화 옴: %s", call.id, number or "번호 표시 없음")
                call.timer = asyncio.create_task(self._answer_later(call))
            elif number and not call.data["number"]:
                call.data["number"] = number
                call.save()
        elif state == "dialing":
            self.busy = True
            if call is not None and call.data["direction"] == "out":
                call.phone_dialing = True
        elif state == "active" and call is not None:
            if ai and not call.ai_answered:
                call.ai_answered = True
                call.data.update(status="active", answered=_now())
                call.save()
                if call.voice is not None:
                    call.voice.begin(GREETING if call.data["direction"] == "in" else PICKED_UP)
            elif not ai:  # 사람이 폰으로 받았거나, AI 가 넘긴 뒤 폰으로 통화한다
                if call.timer is not None:
                    call.timer.cancel()
                transferred = call.ai_answered
                call.data.update(status="active", answered=call.data["answered"] or _now(),
                                 result=call.data["result"] or ("transferred" if transferred else "human"))
                call.save()
                self._stop_voice(call)
        elif state == "ended":
            self.busy = False
            if call is not None:
                if not call.data["result"]:
                    if call.ai_answered:
                        call.data["result"] = "ai"
                    else:
                        call.data["result"] = "missed" if call.data["direction"] == "in" else "no_answer"
                self._finish(call)

    # ---- 받기·걸기·끊기 ----

    async def _answer_later(self, call: Call) -> None:
        s = self.settings.current
        await asyncio.sleep(s.answer_after)
        if self.current is not call or call.ai_answered or call.data["result"]:
            return
        if not self.settings.current.answers(call.data["number"]):
            log.info("%s AI 가 받지 않는 번호/설정 — 폰에서 계속 울린다", call.id)
            return
        log.info("%s AI 가 받는다", call.id)
        prompt = incoming_prompt(self.settings.current, call.data["number"])
        self._start_voice(call, prompt, INCOMING_TOOLS)
        self.device.send({"type": "answer"})

    def dial(self, number: str, task: str) -> Call:
        number = re.sub(r"[\s().-]", "", number)
        if not re.fullmatch(r"\+?[0-9*#]{2,20}", number):
            raise CallError("전화번호가 올바르지 않습니다")
        if not task.strip():
            raise CallError("용건(task)을 적어 주세요")
        if not self.device.online:
            raise CallError("기기가 서버에 연결되어 있지 않습니다")
        if self.device.phone != "slc":  # 블루투스 HFP 서비스 연결까지 된 상태 (components/phone)
            raise CallError(f"기기와 폰이 블루투스로 연결되어 있지 않습니다 (지금: {self.device.phone or '알 수 없음'})")
        if self.busy or self.current is not None:
            raise CallError("지금 통화 중입니다")
        call = self.current = Call(self.store, "out", number, task.strip())
        self.busy = True
        log.info("%s 전화 걸기: %s", call.id, number)
        self._start_voice(call, outgoing_prompt(self.settings.current, number, task), OUTGOING_TOOLS)
        self.device.send({"type": "dial", "number": number})
        call.timer = asyncio.create_task(self._dial_watch(call))
        return call

    async def _dial_watch(self, call: Call) -> None:
        await asyncio.sleep(DIAL_START_S)
        if self.current is call and not call.phone_dialing and not call.ai_answered:
            call.data.update(result="failed", error="폰이 전화를 걸지 않았습니다")
            self.busy = False
            self._finish(call)

    def hangup(self) -> bool:
        if self.current is None:
            return False
        self.device.send({"type": "hangup"})
        return True

    # ---- AI 세션 ----

    def _start_voice(self, call: Call, prompt: str, tools: list[dict]) -> None:
        call.voice = Voice(self._client, self._model, prompt, tools, self.device.send, call, self._record)
        call.voice_task = asyncio.create_task(self._run_voice(call))

    async def _run_voice(self, call: Call) -> None:
        try:
            await call.voice.run()
        except asyncio.CancelledError:
            raise
        except Exception as e:  # Gemini 연결 실패·끊김 → 받은 전화는 대표님께, 건 전화는 끊는다
            log.warning("%s AI 오류: %r", call.id, e)
            if self.current is call:
                self._fail(call, f"AI: {e}")

    def _fail(self, call: Call, error: str) -> None:
        """AI 가 멈췄다: 받은 전화는 대표님께 넘기고, 건 전화는 끊는다"""
        call.data.update(result="failed", error=error)
        call.save()
        self.device.send({"type": "transfer" if call.data["direction"] == "in" else "hangup"})

    def _stop_voice(self, call: Call) -> None:
        if call.voice_task is not None and not call.voice_task.done():
            call.voice_task.cancel()

    def _finish(self, call: Call) -> None:
        if call.timer is not None and call.timer is not asyncio.current_task():
            call.timer.cancel()
        self._stop_voice(call)
        call.data.update(status="ended", ended=_now())
        call.save()
        call.done.set()
        log.info("%s 통화 끝: %s", call.id, call.data["result"])
        if self.current is call:
            self.current = None
