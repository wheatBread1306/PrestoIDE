# res/prestoide.svg から res/prestoide.ico を作る。Edge と Pillow が要る。 python scripts/make-icon.py
import subprocess, tempfile
from pathlib import Path
from PIL import Image

root = Path(__file__).resolve().parent.parent
edge = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
svg = (root / "res/prestoide.svg").read_text(encoding="utf-8")
images = []
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
    tmp = Path(tmp)
    for n in (16, 20, 24, 32, 40, 48, 64, 128, 256):
        page, png = tmp / f"{n}.html", tmp / f"{n}.png"
        page.write_text(f"<meta charset=utf-8><style>body{{margin:0}}svg{{display:block;width:{n}px;height:{n}px}}</style>{svg}", encoding="utf-8")
        subprocess.run([edge, "--headless", "--disable-gpu", f"--user-data-dir={tmp / 'profile'}", "--default-background-color=00000000",
                        "--force-device-scale-factor=1", "--window-size=600,600", f"--screenshot={png}", page.as_uri()],
                       check=True, capture_output=True, timeout=60)
        with Image.open(png) as im:
            images.append(im.convert("RGBA").crop((0, 0, n, n)))
images[-1].save(root / "res/prestoide.ico", append_images=images[:-1], sizes=[im.size for im in images])
