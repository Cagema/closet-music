"""Проверка обновлений через GitHub Releases."""
from __future__ import annotations

import json
import urllib.request

from version import REPO, __version__


def _parse(v: str) -> tuple[int, ...]:
    parts = []
    for chunk in v.strip().lstrip("v").split("."):
        digits = "".join(ch for ch in chunk if ch.isdigit())
        parts.append(int(digits) if digits else 0)
    return tuple(parts)


def latest_release(timeout: float = 3.0) -> dict | None:
    """Последний релиз или None, если проверить не удалось."""
    if not REPO or "USERNAME" in REPO:
        return None
    url = f"https://api.github.com/repos/{REPO}/releases/latest"
    req = urllib.request.Request(url, headers={"User-Agent": "ClosetMusic",
                                               "Accept": "application/vnd.github+json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            data = json.load(resp)
    except Exception:  # noqa: BLE001
        return None
    tag = str(data.get("tag_name") or "").lstrip("v")
    if not tag:
        return None
    return {"version": tag, "url": data.get("html_url") or "", "current": __version__}


def is_newer(candidate: str, current: str = __version__) -> bool:
    try:
        return _parse(candidate) > _parse(current)
    except Exception:  # noqa: BLE001
        return False
