"""서버 하나(포트 하나)에 기기 연결·웹 페이지·MCP 를 모은다.

  /v1/device   기기 상시 연결 (WebSocket)            device.py
  /, /api/*    웹 페이지                             web.py
  /mcp         MCP (Streamable HTTP) + OAuth 경로    mcp_tools.py, auth.py
"""

import contextlib
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import urlsplit

import httpx
from mcp.server.auth.settings import AuthSettings, ClientRegistrationOptions, RevocationOptions
from mcp.server.transport_security import TransportSecuritySettings
from starlette.applications import Starlette
from starlette.routing import Mount, WebSocketRoute

from .assistant import SettingsStore
from .auth import KeyVerifier, OAuthProvider
from .calls import CallManager, CallStore
from .device import DeviceHub
from .mcp_tools import build_mcp
from .web import web_routes


@dataclass
class Config:
    key: str          # 접속 키 (기기·웹·MCP)
    public_url: str   # 바깥에서 이 서버를 부르는 주소 (예: https://1-2-3-4.sslip.io)
    model: str        # Gemini Live 모델
    data_dir: Path    # 설정·통화 기록·녹음
    record: bool = True


def oauth_possible(public_url: str) -> bool:
    """OAuth 는 HTTPS 에서만 (시험용 localhost 는 예외) — mcp SDK 와 같은 기준"""
    return public_url.startswith("https://") or urlsplit(public_url).hostname in ("localhost", "127.0.0.1", "::1")


def create_app(cfg: Config, client) -> Starlette:
    public_url = cfg.public_url.rstrip("/")
    resource = f"{public_url}/mcp"
    device = DeviceHub(cfg.key)
    manager = CallManager(CallStore(cfg.data_dir / "calls"), SettingsStore(cfg.data_dir / "settings.json"),
                          device, client, cfg.model, cfg.record)
    device.manager = manager

    oauth = None
    if oauth_possible(public_url):  # claude.ai 커넥터: OAuth. Claude Code 등: 접속 키를 Bearer 로
        oauth = OAuthProvider(cfg.key, public_url, resource, cfg.data_dir / "oauth.json")
        mcp = build_mcp(manager, auth_server_provider=oauth, auth=AuthSettings(
            issuer_url=public_url, resource_server_url=resource, validate_token_resource=True,
            client_registration_options=ClientRegistrationOptions(enabled=True),
            revocation_options=RevocationOptions(enabled=True)))
    else:  # HTTPS 가 아니면 접속 키만
        mcp = build_mcp(manager, token_verifier=KeyVerifier(cfg.key, resource), auth=AuthSettings(
            issuer_url=public_url, resource_server_url=resource, validate_token_resource=True))
    # 앞의 Caddy 가 Host 를 바꾸지 않으므로 DNS 리바인딩 검사(localhost 전용)는 끈다 — 인증이 따로 있다
    mcp_app = mcp.streamable_http_app(
        transport_security=TransportSecuritySettings(enable_dns_rebinding_protection=False))

    @contextlib.asynccontextmanager
    async def lifespan(app: Starlette):
        async with httpx.AsyncClient(timeout=60, follow_redirects=True) as http, mcp.session_manager.run():
            app.state.http = http
            yield

    routes = [WebSocketRoute("/v1/device", device.endpoint), *web_routes(manager, cfg.key, public_url, oauth),
              Mount("/", app=mcp_app)]
    app = Starlette(routes=routes, lifespan=lifespan)
    app.state.manager = manager
    return app
