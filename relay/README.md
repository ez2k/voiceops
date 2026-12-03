# AI CallBridge 서버 (relay)

기기(ESP32)가 늘 붙어 있는 서버입니다. 포트 하나에서 이것들을 냅니다:

| 주소 | 하는 일 |
|---|---|
| `/v1/device` | 기기 상시 연결 (WebSocket, 접속 키). 폰 이벤트·명령은 JSON, 통화 음성은 μ-law 8kHz 바이너리 — 모양은 [`geminirelay/device.py`](geminirelay/device.py) 머리말 |
| `/` | 비서 관리 웹 페이지: 상태, 전화 걸기, 통화 기록(대화·메모·녹음), 비서 설정, Claude 연결 안내 |
| `/install.html` | 펌웨어 설치·기기 설정 (Web Serial). 펌웨어는 GitHub Pages 의 최신 빌드를 받아 넘깁니다 (`/firmware/*`) |
| `/mcp` | MCP (Streamable HTTP): `make_call`, `get_call`, `list_calls`, `hang_up`, `device_status` |

```
폰 ⇄ ESP32 ──(μ-law 8kHz, 1초 8KB)──> 이 서버 ──(Gemini Live, 24kHz)──> Gemini
                                         ├ 웹 페이지 (비서 설정·통화 기록·전화 걸기)
                                         └ MCP (Claude 에서 전화 걸기·기록 보기)
```

서버가 하는 일:
- **통화 관리**: 전화가 오면 설정한 초만큼 기다렸다가 AI 로 받으라고 기기에 시킵니다 (그 사이 폰으로 직접 받으면 AI 는 끼지 않음). AI 가 받지 않을 번호는 폰에서 계속 울리게 둡니다. 걸 때는 번호와 용건으로 AI 가 겁니다.
- **AI 대화**: 비서 설정으로 통화마다 지시문을 만들어 Gemini Live 와 대화합니다. 도구: 끊기, 대표님께 연결(받은 전화), 키 누르기(건 전화의 ARS), 메모.
- **음성 변환·흐름 제어**: 상대 음성 μ-law → PCM 8kHz, AI 음성 24kHz → 8kHz → μ-law. Gemini 는 몇 초 분량을 한꺼번에 만들지만 기기가 내보내는 것보다 1초 이상 앞서지 않게 나눠 보냅니다 (한꺼번에 쏟으면 통화 중 좁아진 기기 Wi-Fi 에서 TCP 가 수 초씩 멈췄습니다. [xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server)의 흐름 제어와 같은 방식). 상대가 끼어들면 안 보낸 AI 음성은 버리고 기기 대기열도 비웁니다.
- **기록**: 통화마다 `data/calls/<id>.json`(번호, 결과, 대화, 메모), 녹음 `<id>_caller.wav`(상대)·`<id>_ai.wav`(AI). 끄려면 `--no-record`.

접속 키(`RELAY_TOKEN`) 하나로 기기, 웹 로그인, MCP 를 모두 지킵니다. Gemini API 키는 이 서버에만 둡니다.

## 한 번에 설치 (Debian·Ubuntu)

```sh
cd ~        # 원하는 디렉토리
curl -fsSL https://raw.githubusercontent.com/ez2k/voiceops/main/relay/install.sh | sudo bash
```

끝에 웹 페이지 주소, 접속 키, MCP 주소가 나옵니다.

- 지금 디렉토리 아래 `voiceops/` 에 설치합니다 (이미 voiceops 저장소 안에서 실행하면 그 저장소를 씁니다). 서비스(`geminirelay`)는 sudo 를 실행한 사용자 권한으로 돕니다.
- 그 안에 다 있습니다: 코드, 파이썬(`.python/`, 필요할 때만), 가상환경(`relay/.venv`), 키 파일(`relay/geminirelay.env`), 비서 설정·통화 기록·Claude 연결 정보(`relay/data/`). 시스템에는 서비스 파일과 Caddy 설정만 생깁니다.
- 암호화는 Caddy 의 Let's Encrypt 인증서로 합니다 (`https://`). 도메인이 있으면 `… | sudo bash -s -- --domain callbridge.example.com`, 없으면 `<공인IP>.sslip.io` (IP 를 이름으로 바꿔 주는 무료 DNS). **claude.ai 커넥터와 브라우저 펌웨어 설치는 HTTPS 에서만 됩니다.**
- 80·443 을 이미 다른 웹 서버(nginx 등)가 쓰고 있으면 Caddy 를 설치하지 않고, 그 서버에 넣을 설정을 보여 줍니다. 이미 쓰던 Caddy 설정도 바꾸지 않습니다. 클라우드 서버라면 보안 그룹(방화벽)에서 80·443 을 여세요.
- 다시 실행하면 코드만 새로 받고 서비스를 다시 띄웁니다 (키·설정·기록·포트는 그대로).
- 포트(기본 8765)를 다른 프로그램이 쓰고 있으면 설치가 멈추고 그 프로그램을 보여 줍니다. 다른 포트로: `… | sudo bash -s -- --port 8766`. 포트와 바깥 주소는 키 파일(`RELAY_PORT=`, `RELAY_PUBLIC_URL=`)에 남습니다.
- `--no-tls`: 암호화 없이 `http://공인IP:포트` 로 엽니다. 시험용입니다 (접속 키와 통화 음성이 그대로 오갑니다). 이때 Claude 는 Claude Code(접속 키 머리말)만 됩니다.

## 손으로 설치 (다른 배포판, Python 3.11 이상)

```sh
git clone https://github.com/ez2k/voiceops.git && cd voiceops
python3 -m venv relay/.venv && relay/.venv/bin/pip install -r relay/requirements.txt
printf 'GEMINI_API_KEY=%s\nRELAY_TOKEN=%s\nRELAY_PUBLIC_URL=%s\n' "여기에-Gemini-API-키" "$(openssl rand -hex 24)" \
    "https://callbridge.example.com" > relay/geminirelay.env
chmod 600 relay/geminirelay.env && cat relay/geminirelay.env   # RELAY_TOKEN = 접속 키
sed -e "s|@DIR@|$PWD|g" -e "s|@USER@|$USER|g" -e "s|@HOST@|127.0.0.1|g" relay/deploy/geminirelay.service \
    | sudo tee /etc/systemd/system/geminirelay.service >/dev/null
sudo systemctl daemon-reload && sudo systemctl enable --now geminirelay
journalctl -u geminirelay -f      # 연결·통화·대화·도구 로그
```

앞에 Caddy 를 둡니다: `deploy/Caddyfile` 을 `/etc/caddy/Caddyfile` 로 복사하고 도메인을 바꾼 뒤 `sudo systemctl reload caddy`.
기기에 넣은 루트 인증서가 Let's Encrypt(ISRG)라서 `cert_issuer acme` 줄을 지워서는 안 됩니다.

## Claude 연결 (MCP)

- **claude.ai·Claude 앱**: Customize → Connectors → **Add custom connector** 에 `https://<서버>/mcp`. 연결하면 이 서버의 로그인 화면이 열리고, 접속 키를 넣어 허락합니다 (OAuth: 클라이언트 자동 등록 → 로그인 → 코드 → 토큰. 발급한 토큰은 `data/oauth.json` 에 남아 서버를 다시 켜도 유지됩니다). 대화 상자가 OAuth 클라이언트 방식을 물으면 **Register automatically** 를 고르세요.
- **Claude Code**: `claude mcp add --transport http callbridge https://<서버>/mcp --header "Authorization: Bearer <접속 키>"`

접속 키를 바꾸려면 키 파일의 `RELAY_TOKEN` 을 바꾸고 `sudo systemctl restart geminirelay` → 기기(설치 페이지 ②)와 Claude Code 에도 새 키를 넣습니다. 웹 로그인은 다시 해야 합니다.

## 시험

```sh
pip install -r requirements.txt pytest
python -m pytest        # 서버를 실제로 띄워 가짜 기기·가짜 Gemini·MCP 클라이언트로, μ-law 를 펌웨어 C 구현과 65536개 값 전부 비교
```

## 확인할 점
- Gemini **무료 등급은 데이터가 구글 제품 개선에 쓰입니다.** 고객 통화는 유료 등급 키를 쓰세요.
- Gemini Live 세션은 길이 제한이 있습니다. 끊기면 받은 전화는 대표님 폰으로 넘기고, 건 전화는 끊습니다.
- 기기는 한 대만 붙습니다. 새로 붙으면 예전 연결을 닫습니다.
