"""접속 키 하나로 기기·웹 페이지·MCP 를 지킨다.

- 기기          WebSocket 머리말 Authorization: Bearer <접속 키>
- 웹 페이지     로그인(접속 키) → 쿠키 (접속 키에서 HMAC 으로 만든 값. 접속 키를 바꾸면 모두 다시 로그인)
- MCP           Claude Code 등은 Authorization: Bearer <접속 키> 를 그대로 쓴다.
                claude.ai 커스텀 커넥터는 OAuth 를 쓴다: 클라이언트 자동 등록(DCR) → /authorize → 이 서버의
                로그인 페이지에서 접속 키 입력 → 코드 → 토큰. 발급한 토큰은 data_dir/oauth.json 에 남긴다
                (서버를 다시 켜도 커넥터를 다시 연결하지 않아도 되게).
"""

import hashlib
import hmac
import json
import secrets
import time
from pathlib import Path

from mcp.server.auth.provider import (AccessToken, AuthorizationCode, AuthorizationParams, RefreshToken,
                                      construct_redirect_uri)
from mcp.shared.auth import OAuthClientInformationFull, OAuthToken

ACCESS_TTL_S = 24 * 3600
CODE_TTL_S = 300
LOGIN_TTL_S = 600


def key_ok(key: str, given: str | None) -> bool:
    return bool(given) and hmac.compare_digest(given.encode(), key.encode())


def bearer_ok(key: str, header: str | None) -> bool:
    return bool(header) and header.lower().startswith("bearer ") and key_ok(key, header[7:].strip())


def web_cookie(key: str) -> str:
    return hmac.new(key.encode(), b"callbridge-web", hashlib.sha256).hexdigest()


class KeyVerifier:
    """접속 키만 받는 MCP 토큰 확인 (HTTPS 가 아니라 OAuth 를 열 수 없을 때)"""

    def __init__(self, key: str, resource: str) -> None:
        self._key = key
        self._resource = resource

    async def verify_token(self, token: str) -> AccessToken | None:
        return AccessToken(token=token, client_id="key", scopes=[], resource=self._resource) \
            if key_ok(self._key, token) else None


class OAuthProvider:
    """mcp SDK 의 OAuthAuthorizationServerProvider. 로그인은 접속 키 하나."""

    def __init__(self, key: str, public_url: str, resource: str, path: Path) -> None:
        self._key = key
        self._public_url = public_url
        self._resource = resource
        self._path = path
        self._logins: dict[str, tuple[str, AuthorizationParams, float]] = {}  # 로그인 기다리는 요청
        self._codes: dict[str, AuthorizationCode] = {}
        state = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
        self._clients = {k: OAuthClientInformationFull.model_validate(v) for k, v in state.get("clients", {}).items()}
        # 액세스 토큰 → (토큰, 함께 준 리프레시 토큰)
        self._access = {k: (AccessToken.model_validate(v["token"]), v["refresh"]) for k, v in state.get("access", {}).items()}
        self._refresh = {k: RefreshToken.model_validate(v) for k, v in state.get("refresh", {}).items()}

    def _save(self) -> None:
        now = time.time()
        self._access = {k: v for k, v in self._access.items() if v[0].expires_at > now}
        state = {"clients": {k: v.model_dump(mode="json") for k, v in self._clients.items()},
                 "access": {k: {"token": t.model_dump(mode="json"), "refresh": r} for k, (t, r) in self._access.items()},
                 "refresh": {k: v.model_dump(mode="json") for k, v in self._refresh.items()}}
        self._path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self._path.with_suffix(".tmp")
        tmp.write_text(json.dumps(state), encoding="utf-8")
        tmp.chmod(0o600)
        tmp.replace(self._path)

    # ---- 클라이언트 등록 ----

    async def get_client(self, client_id: str) -> OAuthClientInformationFull | None:
        return self._clients.get(client_id)

    async def register_client(self, client_info: OAuthClientInformationFull) -> None:
        self._clients[client_info.client_id] = client_info
        self._save()

    # ---- 로그인 ----

    async def authorize(self, client: OAuthClientInformationFull, params: AuthorizationParams) -> str:
        login_id = secrets.token_urlsafe(16)
        self._logins[login_id] = (client.client_id, params, time.time() + LOGIN_TTL_S)
        return f"{self._public_url}/login?oauth={login_id}"

    def login_client(self, login_id: str) -> str | None:
        """로그인 페이지에 보여 줄 클라이언트 이름 (없거나 시간이 지났으면 None)"""
        req = self._logins.get(login_id)
        if req is None or req[2] < time.time():
            return None
        client = self._clients.get(req[0])
        return (client.client_name if client else None) or req[0]

    def approve(self, login_id: str) -> str | None:
        """접속 키를 확인한 뒤: 코드를 붙인 돌아갈 주소"""
        req = self._logins.pop(login_id, None)
        if req is None or req[2] < time.time():
            return None
        client_id, params, _ = req
        code = secrets.token_urlsafe(32)
        self._codes[code] = AuthorizationCode(
            code=code, scopes=params.scopes or [], expires_at=time.time() + CODE_TTL_S, client_id=client_id,
            code_challenge=params.code_challenge, redirect_uri=params.redirect_uri,
            redirect_uri_provided_explicitly=params.redirect_uri_provided_explicitly, resource=self._resource)
        return construct_redirect_uri(str(params.redirect_uri), code=code, state=params.state)

    # ---- 토큰 ----

    async def load_authorization_code(self, client: OAuthClientInformationFull, authorization_code: str):
        code = self._codes.get(authorization_code)
        return code if code and code.client_id == client.client_id and code.expires_at > time.time() else None

    async def exchange_authorization_code(self, client: OAuthClientInformationFull,
                                          authorization_code: AuthorizationCode) -> OAuthToken:
        self._codes.pop(authorization_code.code, None)
        return self._issue(client.client_id, authorization_code.scopes)

    async def load_refresh_token(self, client: OAuthClientInformationFull, refresh_token: str):
        token = self._refresh.get(refresh_token)
        return token if token and token.client_id == client.client_id else None

    async def exchange_refresh_token(self, client: OAuthClientInformationFull, refresh_token: RefreshToken,
                                     scopes: list[str]) -> OAuthToken:
        self._drop(refresh_token.token)
        return self._issue(client.client_id, scopes or refresh_token.scopes)

    async def load_access_token(self, token: str) -> AccessToken | None:
        if key_ok(self._key, token):  # Claude Code 등: 접속 키를 그대로
            return AccessToken(token=token, client_id="key", scopes=[], resource=self._resource)
        found = self._access.get(token)
        return found[0] if found and found[0].expires_at > time.time() else None

    async def revoke_token(self, token: AccessToken | RefreshToken) -> None:
        if isinstance(token, RefreshToken):
            self._drop(token.token)
        elif token.token in self._access:
            self._drop(self._access[token.token][1])
        self._save()

    def _issue(self, client_id: str, scopes: list[str]) -> OAuthToken:
        access, refresh = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
        self._access[access] = (AccessToken(token=access, client_id=client_id, scopes=scopes,
                                            expires_at=int(time.time()) + ACCESS_TTL_S, resource=self._resource),
                                refresh)
        self._refresh[refresh] = RefreshToken(token=refresh, client_id=client_id, scopes=scopes,
                                              resource=self._resource)
        self._save()
        return OAuthToken(access_token=access, expires_in=ACCESS_TTL_S, refresh_token=refresh,
                          scope=" ".join(scopes) or None)

    def _drop(self, refresh: str) -> None:
        """리프레시 토큰과, 그것으로 받은 액세스 토큰을 지운다"""
        self._refresh.pop(refresh, None)
        self._access = {k: v for k, v in self._access.items() if v[1] != refresh}
