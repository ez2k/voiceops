# AI CallBridge

휴대폰을 "차량용 핸즈프리"처럼 ESP32에 블루투스로 연결해, 010 회선으로 오는 전화를 AI 비서가 받고, AI 비서가 전화를 걸게 합니다.

```
단독형    휴대폰 ⇄ 블루투스 HFP ⇄ ESP32-WROOM-32 ⇄ Wi-Fi ⇄ AI CallBridge 서버(relay/) ⇄ Gemini Live
                                                                └ 웹 페이지(비서 설정·통화 기록·전화 걸기·펌웨어 설치), MCP(Claude)
PC 연결형 휴대폰 ⇄ 블루투스 HFP ⇄ ESP32-WROOM-32 ⇄ USB ⇄ PC 브리지 ⇄ Gemini Live (또는 PC 스피커·마이크)
```

| | 단독형 (`standalone/` + `relay/`) | PC 연결형 (`usb-bridge/` + `bridge/`) |
|---|---|---|
| 필요한 것 | ESP32 + USB 전원 + 리눅스 서버 하나 | ESP32 + 항상 켜 둔 PC |
| 설치 | 서버는 명령 한 줄, 펌웨어는 **웹 브라우저로** | ESP-IDF 빌드 + 파이썬 |
| 비서 설정·통화 기록 | **서버 웹 페이지** (대화·메모·녹음) | WAV 녹음 + 대화록 + 접수 메모 파일 |
| 전화 걸기 | 웹 페이지, **Claude(MCP)** | 브리지 명령 |

두 펌웨어는 블루투스 통화 부분(`components/phone`)을 같이 씁니다.

**실험: USB 헤드셋 (`usb-headset/`)** — 블루투스 대신 USB 로 폰에 붙는 방식을 시험하는 ESP32-S3 펌웨어입니다.
폰에 USB 헤드셋(USB Audio Class 2.0 + 헤드셋 버튼 HID)으로 꽂혀서 통화 소리를 1초 뒤 되돌려 보내고 2초마다 "삐" 를 섞습니다.
건 쪽 전화기에서 이 두 소리가 들리는지, 보드의 BOOT 버튼으로 전화를 받고 끊을 수 있는지(안드로이드식 Play/Pause, 아이폰식 Flash)를 봅니다.
설치·로그·시험 순서: https://ez2k.github.io/voiceops/usb-headset/

---

## 단독형

기기(ESP32)는 켜져 있는 동안 서버에 늘 붙어 있습니다. 받을지·걸지·끊을지는 서버가 정하고, 기기는 폰을 움직이고 통화 음성을 서버와 주고받습니다 (전화망과 같은 G.711 μ-law 8kHz, 1초 8KB — 바이너리로).
비서 설정(인사말, 회신 가능 시간, 바로 연결할 사람, 몇 초 뒤에 받을지 등)은 서버 웹 페이지에서 바꾸고, 다음 통화부터 바로 씁니다 (기기를 다시 굽거나 재시작하지 않습니다).

### 준비물
- **ESP32-WROOM-32 개발보드** (ESP32-DevKitC 등. S3·C3·C6는 클래식 블루투스가 없어 안 됩니다)
- 데이터 전송이 되는 USB 케이블, 2.4GHz Wi-Fi
- 전용 휴대폰 (블루투스 핸즈프리를 지원하는 일반 스마트폰)
- 리눅스 서버 (Debian·Ubuntu, 공인 IP, 80·443 포트) — [relay/README.md](relay/README.md)
- [Google AI Studio](https://aistudio.google.com/apikey) 의 Gemini API 키 (고객 통화는 유료 등급 키 — 무료 등급은 데이터가 제품 개선에 쓰입니다)
- 펌웨어 설치할 때만: PC의 **크롬 또는 엣지** (Web Serial)

### 1. 서버 설치
```sh
cd ~ && curl -fsSL https://raw.githubusercontent.com/ez2k/voiceops/main/relay/install.sh | sudo bash
```
끝에 **웹 페이지 주소**(`https://<IP>.sslip.io` 또는 도메인)와 **접속 키**가 나옵니다. 접속 키 하나로 웹 로그인, 기기, Claude 연결을 모두 합니다.

### 2. 펌웨어 설치·기기 설정 (웹 페이지 → 기기·펌웨어 → 설치 페이지)
1. ESP32를 USB로 꽂고 **① ESP32에 설치** → 포트 선택. 처음에는 "지우기"를 선택하세요 (업데이트할 때 지우지 않으면 설정과 페어링이 남습니다).
2. **② 기기 연결** → Wi-Fi 이름·비밀번호를 넣습니다. 서버 주소와 접속 키는 자동으로 채워져 있습니다 → **저장하고 재시작**.
3. **폰 페어링** → 폰의 블루투스 설정에서 **AI CallBridge** 선택. 로그에 `폰 연결 상태: slc` 가 뜨면 완료 (이후 자동 재연결).
4. 웹 페이지 위쪽에 **기기 연결됨 · 폰 연결됨**이 보이면 끝입니다.

설치 페이지는 서버(`/install.html`)와 [GitHub Pages](https://ez2k.github.io/voiceops/)에 같은 것이 있습니다. 서버를 `--no-tls`(http)로 설치했다면 브라우저가 USB 시리얼을 막으므로 GitHub Pages 쪽을 쓰고 서버 주소·접속 키를 직접 넣으세요.

### 3. 비서 설정 (웹 페이지 → 비서 설정)
대표 이름·호칭·소속, 첫 인사, 회신 가능 시간, 바로 연결할 사람·경우, 추가 지시(회사 소개·자주 묻는 질문), AI 가 받을지·몇 초 뒤에 받을지, AI 가 받지 않을 번호.
아래에 AI 에게 실제로 주는 지시문이 미리보기로 나옵니다. AI 임을 밝히기(AI 기본법), 일정·위치·연락처 비공개, 송금·인증번호 요구 거절은 늘 들어갑니다.

### 4. 전화 받기·걸기
- **받기**: 벨이 설정한 초만큼 울리면 AI 가 받습니다. 그 사이 폰으로 직접 받으면 AI 는 끼지 않습니다. AI 는 메모(`save_note`)를 남기고, 바로 연결할 사람이면 폰 본체로 넘기고(`transfer_to_human`), 끝나면 끊습니다.
- **걸기**: 웹 페이지 **전화**에서 번호와 용건을 넣거나, Claude 에게 부탁합니다 (아래). AI 가 AI 비서임을 밝히고 용건을 처리한 뒤 정해진 것을 메모로 남깁니다. ARS 는 키를 눌러 지나갑니다.
- **통화 기록**: 대화 전체, 메모, 녹음(상대·AI 따로)이 남습니다.

### 5. Claude 에서 쓰기 (MCP)
웹 페이지 **Claude 연결**에 주소와 방법이 있습니다. 도구: `make_call`(번호, 용건), `get_call`(통화 기록, 끝날 때까지 기다리기), `list_calls`, `hang_up`, `device_status`.
- **claude.ai·Claude 앱**: Customize → Connectors → **Add custom connector** 에 `https://<서버>/mcp` → 이 서버의 로그인 화면에서 접속 키 입력 → 허락. 대화 상자가 OAuth 클라이언트 방식을 물으면 **Register automatically**(자동 등록)를 고르세요. HTTPS 서버에서만 됩니다.
- **Claude Code**: `claude mcp add --transport http callbridge https://<서버>/mcp --header "Authorization: Bearer <접속 키>"`

### 6. 업데이트
서버에서 설치 명령을 다시 실행 → 웹 페이지 → 기기·펌웨어 → 설치 페이지에서 ① 설치(지우지 않기). 서버와 펌웨어는 같은 버전끼리 맞춰 씁니다.

### 기기 로그로 확인할 것 (설치 페이지 ③)

| 때 | 로그 |
|---|---|
| 켜질 때 | `link: 서버에 연결됨` — 안 붙으면 `서버가 연결을 거절했습니다 (HTTP 403)` = 접속 키가 틀림 |
| 전화가 올 때 | `전화가 옵니다`, `발신 번호: …` → (서버가 정한 시간 뒤) `AI 가 전화를 받습니다` → `AI 응대 시작` |
| 폰이 벨소리를 기기로 보낼 때 | `음성 채널 열림 (벨소리) — 받을 때까지 대기` — 정상입니다 |
| AI 가 걸 때 | `AI 가 전화를 겁니다: …` → (상대가 받으면) `AI 응대 시작` |
| 폰으로 직접 걸 때 | `폰에서 거는 전화 — 소리는 폰 본체로` — AI 는 끼지 않습니다 |
| 통화 중 5초마다 | `call stats: … ai rx=…KB/s buffered=…ms prebuf=…ms underruns=… send_fails=… wifi=…dBm` — `underruns` 가 늘지 않아야 합니다. `wifi` 가 -67dBm 보다 낮으면 약함 |
| (같은 때) 블루투스 구간 | `sco stats: sco=16000B/s frames=… bad=0 gap_max=…ms txfail=0` |

대화 내용과 메모는 서버 웹 페이지(통화 기록)와 서버 로그(`journalctl -u geminirelay -f`)에 있습니다.

### 확인할 점
- **메모리**: PSRAM 이 없는 칩에 블루투스·Wi-Fi·TLS 를 함께 올립니다. `call stats` 의 `min=` 이 수 KB 이하로 떨어지거나 재부팅이 반복되면 메모리 부족입니다.
- **무선 공존**: 블루투스 통화 중 ESP32 가 받는 속도는 실측 22~30KB/s 입니다. 그래서 서버가 Gemini 음성(24kHz)을 μ-law 8kHz(1초 8KB)로 바꾸고, 실시간 속도로(1초만 앞서) 나눠 보냅니다.
- **인계**: 소리가 폰 본체로 넘어가므로 폰 근처에 사람이 있어야 합니다. 서버 연결이 끊기면 AI 가 맡던 통화는 사람에게 넘기고, 서버가 없으면 AI 가 받지 않고 폰에서 그냥 울립니다.
- **녹음**: 서버가 통화마다 녹음을 남깁니다 (끄려면 서비스에 `--no-record`). 고객에게 녹음을 알리는 문구를 첫 인사에 넣는 것을 권합니다.

### 시리얼 명령 (설치 페이지가 쓰는 것, 115200bps)

| 명령 | 하는 일 |
|---|---|
| `cfg show` | 현재 설정 (비밀번호·접속 키는 가림)과 펌웨어 빌드 번호 |
| `cfg set <키> <값>` | `wifi_ssid`, `wifi_pass`, `server`(`https://…`·`http://…`), `key` |
| `cfg reboot` | 재시작 (설정 적용) |
| `pair` | 새 폰 페어링 허용 |
| `status` | 블루투스·Wi-Fi·서버 연결·메모리 상태 |

---

## PC 연결형 (ESP32 + PC)

### 1. 펌웨어 굽기 (ESP-IDF v6.1 필요 → [설치 가이드](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32/get-started/index.html))
```bash
cd usb-bridge
idf.py set-target esp32
idf.py build
idf.py -p COM5 flash          # 맥: idf.py -p /dev/cu.usbserial-XXXX flash
```
`idf.py monitor`는 쓰지 마세요. USB 시리얼을 이진 프로토콜로 쓰기 때문에 깨진 글자만 보입니다. 로그는 PC 브리지 화면에 `·`로 표시됩니다.

### 2. PC 브리지 실행
```bash
cd bridge
python -m venv .venv
# 윈도우: .venv\Scripts\activate     맥: source .venv/bin/activate
pip install -r requirements.txt
python -m serial.tools.list_ports                                   # 포트 확인

# AI 응대 (prompt.md 를 회사 내용으로 고친 뒤)
# 윈도우 PowerShell: $env:GEMINI_API_KEY="키"     맥: export GEMINI_API_KEY=키
python -m callbridge --port COM5 --ai gemini --auto-answer 2

# 사람이 PC 스피커·마이크로 통화 (음성 경로 확인용)
python -m callbridge --port COM5
```
페어링은 단독형과 같습니다 (새 폰은 브리지에서 `pair` 입력).

**명령**: `answer`, `hangup`, `dial <번호>`, `dtmf <숫자>`, `audio off`(소리를 폰 본체로), `audio on`, `pair`, `status`, `quit`

**기록**: `calls/날짜-시간_번호.wav`(스테레오 녹음: 왼쪽 상대, 오른쪽 우리), `.txt`(AI 대화록), `calls/notes.jsonl`(접수 메모)

**PC ⇄ ESP32 프로토콜**: USB 시리얼 921600bps, 프레임 `A5 5A | type | len(2, LE) | payload | crc16(2, LE)` (CRC-16/CCITT-FALSE). type: `0x01` 이벤트, `0x02` 로그, `0x03` PCM 음성, `0x10` 명령. 폰에서 음성 프레임이 하나 오면 같은 길이의 우리 쪽 음성을 하나 돌려보내 시계 차이로 지연이 쌓이지 않게 합니다.

---

## 폴더 구조
```
components/phone/        공용: 블루투스 HFP 핸즈프리, 페어링, 재연결, 통화 음성 (콜백 인터페이스)
standalone/              단독형 펌웨어
  main/agent.c           통화 흐름: 폰 이벤트 → 서버, 서버 명령(받기·걸기·끊기·넘기기·키) → 폰
  main/server_link.c     서버 상시 연결 (WebSocket: 명령 JSON + μ-law 음성 바이너리, 지터 버퍼)
  main/g711.c            G.711 μ-law ⇄ 16bit PCM
  main/console.c         시리얼 설정 명령 (cfg …)
  main/settings.c        설정 저장 (NVS: Wi-Fi, 서버 주소, 접속 키)
  host_test/             PC에서 도는 C 테스트
relay/                   AI CallBridge 서버 (기기 연결, Gemini Live, 비서 설정, 통화 기록, 웹 페이지, MCP)
web/                     웹 페이지: index.html(비서 관리), install.html(펌웨어 설치), login.html
usb-bridge/              PC 연결형 펌웨어 (USB 프레임 링크)
usb-headset/             실험: ESP32-S3 USB 헤드셋 펌웨어 (main/tusb: 디스크립터, web/: 설치·로그 페이지)
bridge/                  PC 브리지 (파이썬: 링크, Gemini endpoint, 녹음)
.github/workflows/       펌웨어 빌드 + 설치 페이지 배포(GitHub Pages) + 테스트
```

## 테스트
- `standalone/host_test/run.sh` — μ-law, 서버 연결(`server_link.c`: 주소·명령·음성·지터 버퍼·재연결)을 가짜 WebSocket 으로, 통화 흐름(`agent.c`: 받기·사람이 먼저 받기·부재중·AI 걸기·인계·서버 끊김)을 가짜 폰으로. cJSON 이 필요합니다 (Ubuntu: `libcjson-dev`)
- `cd relay && python -m pytest` — 서버를 실제로 띄워 가짜 기기·가짜 Gemini 로 받기·걸기, MCP(접속 키·OAuth), 웹 API, 음성 흐름 제어. μ-law 를 펌웨어 C 구현과 전부 비교
- `cd web/test && npm install && npm test` — 설치 페이지(가짜 시리얼 기기)와 비서 관리 페이지(가짜 서버 API)
- `cd bridge && pip install pytest && python -m pytest` — PC 브리지 전체 (C 프레임 코덱 교차 검증, 가짜 Gemini 세션)
- `usb-headset/host_test/run.sh` — USB 헤드셋 실험 펌웨어의 BOOT 버튼 누름 패턴(1번·2번·길게, 떨림 걸러내기)

세 펌웨어 모두 GitHub Actions(ESP-IDF v6.1)에서 빌드되고, 위 테스트와 Let's Encrypt 인증서 체인 확인, 서버 설치 스크립트(실제 우분투 systemd)도 CI 에서 돌아갑니다 (`.github/workflows/checks.yml`).
