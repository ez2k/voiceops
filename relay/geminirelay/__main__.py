"""python -m geminirelay

환경변수: GEMINI_API_KEY (필수), RELAY_TOKEN (필수, 접속 키), RELAY_PUBLIC_URL (바깥 주소), RELAY_PORT, GEMINI_MODEL
"""

import argparse
import logging
import os
import sys
from pathlib import Path

import uvicorn
from google import genai

from .app import Config, create_app


def main() -> None:
    p = argparse.ArgumentParser(description="AI CallBridge 서버: 기기 상시 연결 + Gemini Live + 웹 페이지 + MCP")
    p.add_argument("--host", default="127.0.0.1", help="듣는 주소 (기본: 이 서버 안에서만 — 앞에 Caddy 같은 TLS 프록시를 둔다)")
    p.add_argument("--port", type=int, default=int(os.environ.get("RELAY_PORT", "8765")),
                   help="듣는 포트 (기본: RELAY_PORT 환경변수, 없으면 8765)")
    p.add_argument("--model", default=os.environ.get("GEMINI_MODEL", "gemini-3.8-live"), help="Gemini Live 모델")
    p.add_argument("--data-dir", type=Path, default=Path(os.environ.get("RELAY_DATA_DIR", "data")),
                   help="비서 설정, 통화 기록·녹음, Claude 연결 정보를 둘 곳")
    p.add_argument("--no-record", action="store_true", help="통화 녹음(WAV)을 남기지 않는다")
    args = p.parse_args()

    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s")
    key = os.environ.get("RELAY_TOKEN", "")
    if len(key) < 16:
        sys.exit("RELAY_TOKEN 환경변수에 16자 이상의 접속 키를 넣으세요 (기기·웹 페이지·Claude 연결에 같은 값을 씁니다)")
    if not os.environ.get("GEMINI_API_KEY"):
        sys.exit("GEMINI_API_KEY 환경변수가 필요합니다")
    public_url = os.environ.get("RELAY_PUBLIC_URL") or f"http://127.0.0.1:{args.port}"

    app = create_app(Config(key=key, public_url=public_url, model=args.model, data_dir=args.data_dir,
                            record=not args.no_record), genai.Client())
    logging.info("듣는 중: %s:%d — 바깥 주소 %s (모델 %s)", args.host, args.port, public_url, args.model)
    uvicorn.run(app, host=args.host, port=args.port, log_level="warning")


if __name__ == "__main__":
    main()
