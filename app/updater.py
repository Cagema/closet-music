"""Проверка и установка обновлений через GitHub Releases."""
from __future__ import annotations

import hashlib
import json
import re
import shutil
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

from version import REPO, __version__

EXE_ASSET = "ClosetMusic.exe"
SHA_ASSET = "ClosetMusic.exe.sha256"


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: ANN001
        return None


def _parse(v: str) -> tuple[int, ...]:
    parts = []
    for chunk in v.strip().lstrip("v").split("."):
        digits = "".join(ch for ch in chunk if ch.isdigit())
        parts.append(int(digits) if digits else 0)
    return tuple(parts)


def is_newer(candidate: str, current: str = __version__) -> bool:
    try:
        return _parse(candidate) > _parse(current)
    except Exception:  # noqa: BLE001
        return False


def _tag_from_redirect(timeout: float = 6.0) -> str | None:
    """Версия последнего релиза без GitHub API: читаем редирект releases/latest.

    Так нет лимита на запросы (60/час с одного IP), который ломает проверку
    у пользователей за NAT.
    """
    url = f"https://github.com/{REPO}/releases/latest"
    req = urllib.request.Request(url, headers={"User-Agent": "ClosetMusic"})
    opener = urllib.request.build_opener(_NoRedirect)
    try:
        with opener.open(req, timeout=timeout) as resp:
            location = resp.headers.get("Location") or ""
    except urllib.error.HTTPError as exc:
        location = exc.headers.get("Location") or ""
    except Exception:  # noqa: BLE001
        return None

    match = re.search(r"/releases/tag/([^/?#]+)", location or "")
    return match.group(1).lstrip("v") if match else None


def latest_release(timeout: float = 4.0) -> dict | None:
    """Последний релиз: версия, страница и ссылки на файлы."""
    if not REPO or "USERNAME" in REPO:
        return None

    tag = _tag_from_redirect()
    if tag:
        base = f"https://github.com/{REPO}/releases"
        return {
            "version": tag,
            "url": f"{base}/tag/v{tag}",
            "exe_url": f"{base}/download/v{tag}/{EXE_ASSET}",
            "sha_url": f"{base}/download/v{tag}/{SHA_ASSET}",
            "current": __version__,
            "newer": is_newer(tag),
        }

    # запасной путь: официальный API
    url = f"https://api.github.com/repos/{REPO}/releases/latest"
    req = urllib.request.Request(url, headers={"User-Agent": "ClosetMusic",
                                               "Accept": "application/vnd.github+json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            data = json.load(resp)
    except Exception:  # noqa: BLE001
        return None

    api_tag = str(data.get("tag_name") or "").lstrip("v")
    if not api_tag:
        return None
    assets = {a.get("name"): a.get("browser_download_url") for a in data.get("assets", [])}
    return {
        "version": api_tag,
        "url": data.get("html_url") or "",
        "exe_url": assets.get(EXE_ASSET),
        "sha_url": assets.get(SHA_ASSET),
        "current": __version__,
        "newer": is_newer(api_tag),
    }


# ----------------------------------------------------------------------
def download(url: str, dest: Path, progress=None, timeout: float = 20.0) -> Path:
    """Скачать файл с прогрессом (progress(0..1))."""
    req = urllib.request.Request(url, headers={"User-Agent": "ClosetMusic"})
    limit = 128 * 1024 * 1024
    with urllib.request.urlopen(req, timeout=timeout) as resp, open(dest, "wb") as fh:
        total = int(resp.headers.get("Content-Length") or 0)
        if total > limit:
            raise RuntimeError("файл обновления слишком большой")
        done = 0
        while True:
            chunk = resp.read(262144)
            if not chunk:
                break
            fh.write(chunk)
            done += len(chunk)
            if done > limit:
                raise RuntimeError("файл обновления слишком большой")
            if progress and total:
                progress(min(done / total, 1.0))
    return dest


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def expected_sha(sha_url: str) -> str | None:
    try:
        req = urllib.request.Request(sha_url, headers={"User-Agent": "ClosetMusic"})
        with urllib.request.urlopen(req, timeout=10) as resp:
            text = resp.read().decode("utf-8", "replace").strip()
        return text.split()[0].lower() or None
    except Exception:  # noqa: BLE001
        return None


# ----------------------------------------------------------------------
def can_self_update() -> bool:
    return bool(getattr(sys, "frozen", False))


def old_exe_path() -> Path:
    exe = Path(sys.executable)
    return exe.with_name(exe.stem + ".old.exe")


def cleanup_old() -> None:
    """Удалить прошлую версию, которая осталась после обновления."""
    old = old_exe_path()
    for _ in range(10):
        try:
            if not old.exists():
                return
            old.unlink()
            return
        except OSError:
            time.sleep(0.2)


def apply_update(new_exe: Path) -> None:
    """Заменить текущий exe скачанным. Работает для запущенного файла:
    он переименовывается, а на его место кладётся новый."""
    if not can_self_update():
        raise RuntimeError("обновление доступно только в собранном приложении")

    exe = Path(sys.executable)
    old = old_exe_path()
    try:
        if old.exists():
            old.unlink()
    except OSError:
        pass

    exe.rename(old)  # переименование запущенного exe разрешено
    try:
        shutil.move(str(new_exe), str(exe))
    except Exception:
        old.rename(exe)  # откат, чтобы не остаться без приложения
        raise


def download_update(rel: dict, progress=None) -> Path:
    """Скачать и проверить новую версию. Возвращает путь к скачанному exe."""
    url = rel.get("exe_url")
    if not url:
        raise RuntimeError("в релизе нет файла приложения")
    tmp = Path(tempfile.mkdtemp(prefix="closet_update_")) / EXE_ASSET
    download(url, tmp, progress=progress)

    if tmp.stat().st_size < 300 * 1024:
        raise RuntimeError("скачанный файл подозрительно мал")

    want = expected_sha(rel.get("sha_url") or "")
    if not want:
        raise RuntimeError("в релизе нет корректной SHA-256 — обновление отклонено")
    if sha256(tmp) != want:
        raise RuntimeError("контрольная сумма не совпала — файл повреждён")
    return tmp
