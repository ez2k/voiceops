"""웹 페이지와 그 API.

  /               비서 관리 (상태·전화 걸기·통화 기록·비서 설정·Claude 연결)   web/index.html
  /install.html   펌웨어 설치·기기 설정 (Web Serial)                          web/install.html (GitHub Pages 와 같은 파일)
  /login          접속 키 로그인 (웹 페이지, Claude 커넥터 OAuth)              web/login.html
  /style.css      세 페이지 공통 모양                                         web/style.css
  /firmware/*     최신 펌웨어 (GitHub Pages 에서 받아 그대로 넘긴다 — 같은 주소라 설치 페이지가 바로 쓴다)
  /api/*          로그인 쿠키가 있어야 한다 (/api/login 만 빼고)
"""

import asyncio
import re
from pathlib import Path

from pydantic import ValidationError
from starlette.requests import Request
from starlette.responses import FileResponse, JSONResponse, Response
from starlette.routing import Route

from .assistant import Settings, preview
from .auth import OAuthProvider, key_ok, web_cookie
from .calls import CallError, CallManager

WEB_DIR = Path(__file__).resolve().parents[2] / "web"
FIRMWARE_URL = "https://ez2k.github.io/voiceops/firmware/"
COOKIE = "callbridge"
COOKIE_DAYS = 30


def web_routes(manager: CallManager, key: str, public_url: str, oauth: OAuthProvider | None) -> list[Route]:
    secure = public_url.startswith("https://")
    cookie = web_cookie(key)

    def page(name: str):
        async def endpoint(request: Request) -> Response:
            return FileResponse(WEB_DIR / name, headers={"Cache-Control": "no-cache"})
        return endpoint

    def authed(handler):
        async def endpoint(request: Request) -> Response:
            if not key_ok(cookie, request.cookies.get(COOKIE)):
                return JSONResponse({"error": "로그인이 필요합니다"}, status_code=401)
            return await handler(request)
        return endpoint

    async def body(request: Request) -> dict:
        try:
            data = await request.json()
        except ValueError:
            return {}
        return data if isinstance(data, dict) else {}

    # ---- 로그인 ----

    async def login_info(request: Request) -> Response:
        login_id = request.query_params.get("oauth", "")
        client = oauth.login_client(login_id) if oauth and login_id else None
        return JSONResponse({"oauth_client": client, "oauth_expired": bool(login_id) and client is None})

    async def login(request: Request) -> Response:
        data = await body(request)
        if not key_ok(key, str(data.get("key", ""))):
            await asyncio.sleep(1)  # 마구 넣어 보기를 늦춘다
            return JSONResponse({"error": "접속 키가 맞지 않습니다"}, status_code=401)
        redirect = None
        if data.get("oauth"):
            redirect = oauth.approve(str(data["oauth"])) if oauth else None
            if redirect is None:
                return JSONResponse({"error": "연결 요청이 만료되었습니다. Claude 에서 다시 연결해 주세요"}, status_code=400)
        res = JSONResponse({"ok": True, "redirect": redirect})
        res.set_cookie(COOKIE, cookie, max_age=COOKIE_DAYS * 86400, httponly=True, secure=secure, samesite="strict")
        return res

    async def logout(request: Request) -> Response:
        res = JSONResponse({"ok": True})
        res.delete_cookie(COOKIE)
        return res

    # ---- 상태·설정 ----

    async def status(request: Request) -> Response:
        current = manager.current
        return JSONResponse({"device": manager.device.status(), "busy": manager.busy,
                             "call": current.data if current is not None else None,
                             "server": public_url, "mcp": f"{public_url}/mcp", "oauth": oauth is not None})

    async def get_settings(request: Request) -> Response:
        s = manager.settings.current
        return JSONResponse({"settings": s.model_dump(), "preview": preview(s)})

    async def put_settings(request: Request) -> Response:
        try:
            s = Settings.model_validate(await body(request))
        except ValidationError as e:
            return JSONResponse({"error": e.errors(include_url=False, include_context=False)}, status_code=400)
        manager.settings.save(s)
        return JSONResponse({"settings": s.model_dump(), "preview": preview(s)})

    async def device_config(request: Request) -> Response:
        """설치 페이지가 기기에 넣을 값"""
        return JSONResponse({"server": public_url, "key": key})

    # ---- 통화 ----

    async def list_calls(request: Request) -> Response:
        limit = int(request.query_params.get("limit", "50")) if request.query_params.get("limit", "").isdigit() else 50
        return JSONResponse(manager.store.list(min(limit, 500)))

    async def get_call(request: Request) -> Response:
        call = manager.store.get(request.path_params["id"])
        return JSONResponse(call) if call else JSONResponse({"error": "없는 통화"}, status_code=404)

    async def call_audio(request: Request) -> Response:
        path = manager.store.audio(request.path_params["id"], request.path_params["kind"])
        return FileResponse(path, media_type="audio/wav") if path else Response(status_code=404)

    async def dial(request: Request) -> Response:
        data = await body(request)
        try:
            call = manager.dial(str(data.get("number", "")), str(data.get("task", "")))
        except CallError as e:
            return JSONResponse({"error": str(e)}, status_code=409)
        return JSONResponse(call.data)

    async def hangup(request: Request) -> Response:
        return JSONResponse({"ok": manager.hangup()})

    # ---- 펌웨어 ----

    async def firmware(request: Request) -> Response:
        name = request.path_params["name"]
        if not re.fullmatch(r"[A-Za-z0-9._-]+", name):
            return Response(status_code=404)
        try:
            r = await request.app.state.http.get(FIRMWARE_URL + name)
        except Exception as e:  # noqa: BLE001 — 받지 못한 이유를 그대로 보여 준다
            return JSONResponse({"error": f"펌웨어를 받지 못했습니다: {e}"}, status_code=502)
        return Response(r.content, status_code=r.status_code,
                        media_type=r.headers.get("content-type", "application/octet-stream"),
                        headers={"Cache-Control": "no-cache"})

    return [
        Route("/", page("index.html")),
        Route("/install.html", page("install.html")),
        Route("/login", page("login.html")),
        Route("/style.css", page("style.css")),
        Route("/firmware/{name}", firmware),
        Route("/api/login", login_info, methods=["GET"]),
        Route("/api/login", login, methods=["POST"]),
        Route("/api/logout", logout, methods=["POST"]),
        Route("/api/status", authed(status)),
        Route("/api/settings", authed(get_settings), methods=["GET"]),
        Route("/api/settings", authed(put_settings), methods=["PUT"]),
        Route("/api/device-config", authed(device_config)),
        Route("/api/calls", authed(list_calls), methods=["GET"]),
        Route("/api/calls", authed(dial), methods=["POST"]),
        Route("/api/calls/{id}", authed(get_call)),
        Route("/api/calls/{id}/{kind}.wav", authed(call_audio)),
        Route("/api/hangup", authed(hangup), methods=["POST"]),
    ]
