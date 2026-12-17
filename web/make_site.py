"""GitHub Pages 설치 사이트(site/)를 만든다. CI(web-flasher.yml)가 두 펌웨어를 빌드한 뒤에 부른다.

  python3 web/make_site.py <출력 폴더> <빌드 번호> <빌드 시각>

site/index.html                설치 페이지 (web/install.html — AI CallBridge 서버도 같은 파일을 /install.html 로 낸다)
site/style.css
site/firmware/                 단독형 펌웨어(standalone/build): manifest.json + 부트로더·파티션 표·앱.
                               서버는 /firmware/* 를 여기서 받아 그대로 넘긴다.
site/usb-headset/index.html    USB 헤드셋 실험 페이지 (usb-headset/web/index.html)
site/usb-headset/firmware/     USB 헤드셋 실험 펌웨어(usb-headset/build)

부트로더·파티션 표·앱을 따로 굽도록 매니페스트를 만든다 (주소는 빌드가 만든 flash_args 그대로).
하나로 합친 이미지를 0번지부터 구우면 그 사이의 NVS(설정·페어링)까지 0xFF 로 덮여 지워진다.
"""
import json
import re
import shutil
import sys
from pathlib import Path

WEB = Path(__file__).resolve().parent
ROOT = WEB.parent


def write_firmware(build_dir: Path, dest: Path, template: Path, build: str, built: str) -> None:
    dest.mkdir(parents=True, exist_ok=True)

    parts = []
    for line in (build_dir / "flash_args").read_text().splitlines():
        m = re.fullmatch(r"(0x[0-9a-fA-F]+)\s+(\S+)", line.strip())
        if m:
            src = build_dir / m.group(2)
            shutil.copy(src, dest / src.name)
            parts.append({"path": src.name, "offset": int(m.group(1), 16)})
    parts.sort(key=lambda p: p["offset"])
    if len(parts) != 3:
        sys.exit(f"{build_dir}/flash_args 에서 부트로더·파티션 표·앱 3개를 기대했는데 {len(parts)}개: {parts}")

    manifest = json.loads(template.read_text(encoding="utf-8"))
    manifest["version"] = build
    manifest["built"] = built  # 설치 페이지가 보여 준다 (ESP Web Tools 는 모르는 키를 무시한다)
    manifest["builds"][0]["parts"] = parts
    (dest / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    for p in parts:
        print(f"{dest}: {p['offset']:#08x}  {p['path']}  ({(dest / p['path']).stat().st_size} bytes)")


def main(out: Path, build: str, built: str) -> None:
    write_firmware(ROOT / "standalone" / "build", out / "firmware", WEB / "manifest.json", build, built)
    shutil.copy(WEB / "install.html", out / "index.html")
    shutil.copy(WEB / "style.css", out / "style.css")

    headset = ROOT / "usb-headset"
    write_firmware(headset / "build", out / "usb-headset" / "firmware", headset / "web" / "manifest.json", build, built)
    shutil.copy(headset / "web" / "index.html", out / "usb-headset" / "index.html")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(Path(sys.argv[1]), sys.argv[2], sys.argv[3])
