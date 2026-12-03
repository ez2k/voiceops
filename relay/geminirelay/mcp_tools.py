"""MCP 서버 (/mcp, Streamable HTTP): Claude 에서 전화를 걸고, 받은 전화·메모를 본다."""

import asyncio
from typing import Any

from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError

from .calls import CallError, CallManager

MAX_WAIT_S = 300

INSTRUCTIONS = """\
휴대폰에 블루투스로 붙은 AI 전화 비서입니다. 통화는 실제 전화망으로 나갑니다.
- 전화 걸기: make_call(번호, 용건). 용건에는 AI 비서가 상대에게 말하고 확인할 것을 구체적으로 적습니다
  (예: "12월 5일 저녁 7시 4명 예약. 안 되면 6시~8시 사이 가능한 시간을 물어본다").
  건 뒤에는 get_call(call_id, wait_seconds=120) 으로 끝날 때까지 기다려 결과(대화·메모)를 확인합니다.
- 받은 전화: AI 비서가 대신 받고 메모를 남깁니다. list_calls 로 최근 통화와 메모를, get_call 로 대화 전체를 봅니다.
"""


def _summary(call: dict) -> dict[str, Any]:
    return {k: call[k] for k in ("id", "direction", "number", "task", "status", "result", "started", "notes")}


def build_mcp(manager: CallManager, **auth) -> MCPServer:
    """auth: MCPServer 의 auth / auth_server_provider / token_verifier"""
    mcp = MCPServer(name="AI CallBridge", instructions=INSTRUCTIONS, **auth)

    @mcp.tool()
    async def make_call(number: str, task: str) -> dict[str, Any]:
        """AI 비서가 이 번호로 전화를 걸어 용건을 처리한다. 상대에게 AI 비서임을 밝히고 용건을 말한다.

        number: 전화번호 (숫자, 예: 01012345678)
        task: AI 비서가 이 통화에서 할 일 — 말할 내용, 확인할 것, 안 될 때 대안까지 구체적으로
        돌려주는 call_id 로 get_call 을 불러 결과를 본다.
        """
        try:
            call = manager.dial(number, task)
        except CallError as e:
            raise ToolError(str(e)) from None
        return {"call_id": call.id, "status": call.data["status"]}

    @mcp.tool()
    async def get_call(call_id: str, wait_seconds: int = 0) -> dict[str, Any]:
        """통화 하나의 기록: 상태, 결과, 대화 전체(transcript), 메모(notes).

        wait_seconds: 0 보다 크면 통화가 끝날 때까지 최대 그만큼(최대 300초) 기다렸다가 돌려준다.
        result: ai(AI 가 통화를 마침) transferred(대표님께 넘김) human(사람이 직접 통화) missed(받지 못함)
                no_answer(상대가 안 받음) failed(오류, error 참고)
        """
        current = manager.current
        if wait_seconds > 0 and current is not None and current.id == call_id:
            try:
                await asyncio.wait_for(current.done.wait(), min(wait_seconds, MAX_WAIT_S))
            except TimeoutError:
                pass
        call = manager.store.get(call_id)
        if call is None:
            raise ToolError(f"없는 통화: {call_id}")
        return call

    @mcp.tool()
    async def list_calls(limit: int = 20, direction: str = "") -> list[dict[str, Any]]:
        """최근 통화 목록 (새것부터): 번호, 결과, 메모. direction: in(받은 전화) / out(건 전화) / 빈칸(모두)"""
        calls = manager.store.list(200 if direction else max(1, min(limit, 200)))
        if direction:
            calls = [c for c in calls if c["direction"] == direction][:limit]
        return [_summary(c) for c in calls]

    @mcp.tool()
    async def hang_up() -> dict[str, Any]:
        """지금 통화를 끊는다."""
        if not manager.hangup():
            raise ToolError("지금 통화가 없습니다")
        return {"ok": True}

    @mcp.tool()
    async def device_status() -> dict[str, Any]:
        """기기(서버 연결)·폰(블루투스) 상태와 지금 통화."""
        current = manager.current
        return {**manager.device.status(), "busy": manager.busy,
                "call": _summary(current.data) if current is not None else None}

    return mcp
