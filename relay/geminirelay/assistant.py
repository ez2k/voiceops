"""비서 설정(웹 페이지에서 고친다)과, 설정으로 만드는 AI 지시문·도구.

설정은 data_dir/settings.json 하나에 둔다. 지시문은 통화마다 설정과 상대 번호(걸 때는 용건)로 새로 만든다.
AI 임을 밝히는 것(AI 기본법), 개인정보·송금 요구 거절 같은 규칙은 설정과 관계없이 늘 들어간다.
"""

from pathlib import Path

from pydantic import BaseModel, Field


class Settings(BaseModel):
    owner_name: str = Field("", max_length=40)       # 대표 이름 (예: 이원호)
    owner_title: str = Field("대표", max_length=20)  # 호칭 (예: 대표, 팀장)
    company: str = Field("", max_length=80)          # 소속
    greeting: str = Field("", max_length=200)        # 첫 인사 (비우면 기본 인사)
    callback_hours: str = Field("", max_length=200)  # 회신 가능 시간
    transfer_rules: str = Field("", max_length=500)  # 바로 연결할 사람·경우
    extra: str = Field("", max_length=4000)          # 추가 지시
    auto_answer: bool = True                          # AI 가 전화를 받는다
    answer_after: int = Field(10, ge=0, le=60)        # 벨이 울리고 몇 초 뒤에 받을지 (그 사이에는 사람이 받을 수 있다)
    ring_through: list[str] = Field(default_factory=list, max_length=100)  # AI 가 받지 않는 번호

    def owner(self) -> str:
        """지시문·인사에서 부르는 이름: '이원호 대표님'"""
        name = " ".join(p for p in (self.owner_name.strip(), self.owner_title.strip()) if p)
        return f"{name}님" if name else "담당자님"

    def greeting_text(self) -> str:
        return self.greeting.strip() or f"안녕하세요, {self.owner()}의 AI 비서입니다. 무엇을 도와드릴까요?"

    def answers(self, number: str) -> bool:
        """이 번호로 온 전화를 AI 가 받는가"""
        return self.auto_answer and _digits(number) not in {_digits(n) for n in self.ring_through if _digits(n)}


def _digits(number: str) -> str:
    return "".join(c for c in number if c.isdigit())


class SettingsStore:
    def __init__(self, path: Path) -> None:
        self._path = path
        self.current = Settings.model_validate_json(path.read_text(encoding="utf-8")) if path.exists() else Settings()

    def save(self, settings: Settings) -> None:
        self._path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self._path.with_suffix(".tmp")
        tmp.write_text(settings.model_dump_json(indent=2), encoding="utf-8")
        tmp.replace(self._path)
        self.current = settings


_RULES = """\
- 첫마디에 AI 비서임을 밝힙니다. 사람인지 AI 인지 물으면 AI 라고 분명히 답합니다.
- 짧게 말합니다. 한 번에 한두 문장, 전화 통화답게 자연스럽게.
- 모르는 것은 지어내지 않습니다. "확인해서 연락드리겠습니다"라고 합니다.
- 전화번호·날짜·시간·금액 같은 숫자는 한 번 더 읽어 확인합니다.
- {owner}의 일정·위치·연락처·가족에 관한 것은 알려 주지 않습니다.
- 송금, 계좌번호, 인증번호, 비밀번호 같은 요구는 정중히 거절합니다."""


def incoming_prompt(s: Settings, number: str) -> str:
    owner = s.owner()
    info = [f"- 소속: {s.company.strip()}" if s.company.strip() else "",
            f"- 회신 가능 시간: {s.callback_hours.strip()}" if s.callback_hours.strip() else "",
            f"- 바로 연결할 사람·경우: {s.transfer_rules.strip()}" if s.transfer_rules.strip()
            else "- 바로 연결할 사람·경우: 정해 두지 않았습니다. 연결 요청은 메모로 받습니다."]
    parts = [
        f"# 역할\n당신은 {owner}의 AI 전화 비서입니다. {owner}께 걸려 온 전화를 대신 받았습니다.\n"
        f"상대 전화번호: {number or '표시 없음'}",
        f"# 첫 인사\n\"{s.greeting_text()}\"",
        "# 반드시 지킬 것\n" + _RULES.format(owner=owner)
        + f"\n- {owner} 대신 약속하거나 결정하지 않습니다.",
        f"# {owner} 정보\n" + "\n".join(line for line in info if line),
        "# 전화별 처리\n"
        "- 회신 요청: 이름·용건·연락처를 받아 save_note 로 남깁니다.\n"
        "- 미팅 요청: 가능한 날짜·시간 후보를 2~3개 받아 save_note 로 남깁니다. 확정은 하지 않습니다.\n"
        "- 바로 연결할 사람이거나 급한 일: transfer_to_human 으로 연결합니다.\n"
        "- 바꿔 달라고 하면: 먼저 용건을 묻고, 위 기준에 맞을 때만 연결합니다. 아니면 메모를 받습니다.\n"
        "- 광고·영업 전화: 정중히 거절하고 통화를 끝냅니다.\n"
        "- 택배·배달: 맡길 곳이나 받는 방법을 듣고 save_note 로 남깁니다.",
        "# 마무리\n받은 내용을 짧게 요약해 확인하고, 인사한 뒤 end_call 로 끊습니다.",
    ]
    if s.extra.strip():
        parts.append(f"# 추가 지시\n{s.extra.strip()}")
    return "\n\n".join(parts)


def outgoing_prompt(s: Settings, number: str, task: str) -> str:
    owner = s.owner()
    parts = [
        f"# 역할\n당신은 {owner}의 AI 전화 비서입니다. {owner}을 대신해 {number} 로 전화를 걸었습니다."
        + (f"\n{owner}의 소속: {s.company.strip()}" if s.company.strip() else ""),
        f"# 이번 통화의 용건\n{task.strip()}",
        "# 반드시 지킬 것\n" + _RULES.format(owner=owner)
        + "\n- 상대가 받으면 먼저 인사하고 AI 비서임을 밝힌 뒤 용건을 말합니다."
        + "\n- 용건에 적힌 범위 밖의 약속이나 결정은 하지 않습니다. 필요하면 확인 후 다시 연락드린다고 합니다."
        + "\n- ARS 안내가 나오면 안내에 맞는 번호를 press_keys 로 누릅니다.",
        "# 마무리\n정해진 것(날짜·시간·금액·담당자 등)과 상대가 요청한 것을 save_note 로 남기고, "
        "인사한 뒤 end_call 로 끊습니다. 상대가 받지 않거나 음성사서함이면 바로 end_call 로 끊습니다.",
    ]
    if s.extra.strip():
        parts.append(f"# 추가 지시\n{s.extra.strip()}")
    return "\n\n".join(parts)


def _tool(name: str, description: str, properties: dict | None = None, required: list[str] | None = None) -> dict:
    schema = {"type": "object", "properties": properties or {}}
    if required:
        schema["required"] = required
    return {"name": name, "description": description, "parameters": schema}


_END = _tool("end_call", "인사를 마친 뒤 통화를 끊는다.")
_NOTE = _tool("save_note", "통화 내용을 메모로 남긴다. 대표님이 나중에 본다.", {
    "name": {"type": "string", "description": "상대 이름·소속"},
    "callback_number": {"type": "string", "description": "회신 받을 번호"},
    "request": {"type": "string", "description": "용건, 정해진 내용, 요청 사항"},
    "urgency": {"type": "string", "enum": ["보통", "급함"]},
}, ["request"])

INCOMING_TOOLS = [
    _END,
    _tool("transfer_to_human", "대표님 휴대폰으로 통화를 넘긴다. 바로 연결할 사람이거나 급한 일일 때만.",
          {"reason": {"type": "string", "description": "넘기는 이유 (한 줄)"}}, ["reason"]),
    _NOTE,
]
OUTGOING_TOOLS = [
    _END,
    _tool("press_keys", "ARS 안내에 따라 전화 키패드를 누른다.",
          {"keys": {"type": "string", "description": "누를 키 (0-9, *, #)"}}, ["keys"]),
    _NOTE,
]


def preview(s: Settings) -> str:
    """웹 페이지에 보여 줄 받는 전화 지시문 (예시 번호)"""
    return incoming_prompt(s, "01012345678")
