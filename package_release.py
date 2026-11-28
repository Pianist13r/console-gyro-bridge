"""Create a portable Console Gyro Bridge archive after building exefs.nsp."""
import argparse
import re
from html import escape
from io import BytesIO
from pathlib import Path
from tempfile import NamedTemporaryFile
from urllib.parse import urlsplit
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parent
MODULE = "atmosphere/contents/4200000000475952/"
VERSION = "0.6.9"


def zip_bytes(entries):
    stream = BytesIO()
    with ZipFile(stream, "w") as archive:
        for name, content in entries.items():
            info = ZipInfo(name, (2026, 11, 28, 0, 0, 0))
            info.external_attr = (0o100755 if name.endswith(".sh") else 0o100644) << 16
            archive.writestr(info, content, compress_type=ZIP_DEFLATED)
    return stream.getvalue()


def donation_page(url):
    parts = urlsplit(url)
    post = re.fullmatch(r"/(?:s/)?([A-Za-z][A-Za-z0-9_]*)/([1-9][0-9]*)/?", parts.path)
    routes = {"a", "c", "k", "m", "s", "z", "addemoji", "addlist", "addstickers", "addstyle",
              "addtheme", "auction", "auth", "boost", "call", "confirmphone", "contact", "giftcode",
              "invoice", "iv", "joinchat", "login", "nft", "proxy", "setlanguage", "share", "socks", "web", "www"}
    if (parts.scheme != "https" or parts.netloc.lower() not in {"t.me", "telegram.me"} or
            not post or post[1].lower() in routes or parts.query not in ("", "single") or parts.fragment or
            any(char.isspace() or ord(char) < 32 for char in url)):
        raise ValueError("Copy the public Telegram channel post link, https://t.me/<channel>/<post>.")
    return f"https://t.me/{post[1]}/{post[2]}"


def make_package(out_dir, url=None):
    source_files = [ROOT / name for name in (
        "README.md", "LICENSE", "UPSTREAM.md", "bridge.json", "build.sh", "test.sh",
        "package_release.py", "distribution/install.html", "distribution/COPYING.NEWLIB")]
    for folder in ("source", "tests"):
        source_files.extend(sorted(path for path in (ROOT / folder).rglob("*")
                                   if path.is_file() and path.suffix in {".c", ".cpp", ".h", ".hpp", ".py"}))
    sources = {p.relative_to(ROOT).as_posix(): p.read_bytes() for p in source_files}
    entries = {}
    guide = (ROOT / "distribution/install.html").read_text(encoding="utf-8")
    top = bottom = ""
    if url:
        url = donation_page(url)
        link = escape(url, quote=True)
        top = (f'<p><a class="support" href="{link}">⭐ Поддержать звёздами в Telegram</a><br>'
               'Откройте пост и нажмите платную реакцию ⭐ под ним.</p>')
        bottom = f'<p>Поддержать разработку · <a href="{link}">Пост для звёзд в Telegram</a></p>'
        entries["Поддержать проект — Telegram Stars.url"] = (
            "[InternetShortcut]\r\nURL=" + url + "\r\n").encode("utf-8")
    entries["УСТАНОВКА.html"] = guide.replace("{{SUPPORT_TOP}}", top).replace(
        "{{SUPPORT_BOTTOM}}", bottom).encode("utf-8")
    entries[MODULE + "exefs.nsp"] = (ROOT / "build/exefs.nsp").read_bytes()
    entries[MODULE + "flags/boot2.flag"] = b""
    entries["LICENSE.txt"] = sources["LICENSE"]
    entries["Source.zip"] = zip_bytes(sources)
    archive = zip_bytes(entries)
    with ZipFile(BytesIO(archive)) as verify:
        if verify.testzip() or any(verify.read(name) != data for name, data in entries.items()):
            raise RuntimeError("Release verification failed")
    out_dir.mkdir(parents=True, exist_ok=True)
    suffix = "" if url else "-preview"
    dest = out_dir / f"Console-Gyro-Bridge-{VERSION}{suffix}.zip"
    with NamedTemporaryFile(dir=out_dir, delete=False) as tmp:
        tmp.write(archive)
    Path(tmp.name).replace(dest)
    return dest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument("--donation-url", help="Public Telegram post with paid Star reactions enabled.")
    choice.add_argument("--preview", action="store_true",
                        help="Create a local installation preview without donation links.")
    args = parser.parse_args()
    print(make_package(args.output, args.donation_url))

