"""
Reference images the user attaches in the chat.

They're kept for the whole conversation (until "New" chat) so Claude can look
at them again later. If Pillow is installed (it is bundled in the .exe), big
images are scaled down and re-encoded so they fit comfortably in Claude's
context; otherwise they are passed through as-is when small enough.
"""

from __future__ import annotations

import base64
import io

MAX_SIDE = 1400
MAX_B64_WITHOUT_PILLOW = 3_500_000
ALLOWED = {"image/png", "image/jpeg", "image/webp", "image/gif"}

try:  # optional
    from PIL import Image  # type: ignore
    HAVE_PIL = True
except Exception:  # noqa: BLE001
    HAVE_PIL = False


class ImageError(Exception):
    pass


def sniff_mime(raw: bytes) -> str | None:
    if raw.startswith(b"\x89PNG"):
        return "image/png"
    if raw[:3] == b"\xff\xd8\xff":
        return "image/jpeg"
    if raw[:4] == b"RIFF" and raw[8:12] == b"WEBP":
        return "image/webp"
    if raw[:6] in (b"GIF87a", b"GIF89a"):
        return "image/gif"
    return None


def prepare(name: str, b64: str) -> dict:
    """Returns {"name", "mime", "data" (base64), "width", "height"}."""
    try:
        raw = base64.b64decode(b64, validate=False)
    except Exception as e:  # noqa: BLE001
        raise ImageError(f"{name}: not valid image data ({e})")
    mime = sniff_mime(raw)
    if mime not in ALLOWED:
        raise ImageError(f"{name}: unsupported image type (use PNG, JPG, WEBP or GIF)")
    if HAVE_PIL:
        try:
            img = Image.open(io.BytesIO(raw))
            img.load()
        except Exception as e:  # noqa: BLE001
            raise ImageError(f"{name}: couldn't read the image ({e})")
        w, h = img.size
        if max(w, h) > MAX_SIDE or len(raw) > 1_500_000 or mime in ("image/webp", "image/gif"):
            scale = min(1.0, MAX_SIDE / max(w, h))
            if scale < 1.0:
                img = img.resize((max(1, int(w * scale)), max(1, int(h * scale))), Image.LANCZOS)
            has_alpha = img.mode in ("RGBA", "LA") or (img.mode == "P" and "transparency" in img.info)
            buf = io.BytesIO()
            if has_alpha:
                img.convert("RGBA").save(buf, "PNG", optimize=True)
                mime = "image/png"
            else:
                img.convert("RGB").save(buf, "JPEG", quality=88)
                mime = "image/jpeg"
            raw = buf.getvalue()
            w, h = img.size
        return {"name": name, "mime": mime, "data": base64.b64encode(raw).decode(), "width": w, "height": h}
    data = base64.b64encode(raw).decode()
    if len(data) > MAX_B64_WITHOUT_PILLOW:
        raise ImageError(f"{name}: image is too large. Use a smaller image (under about 2.5 MB), "
                         "or run the helper .exe, which can shrink images automatically.")
    return {"name": name, "mime": mime, "data": data, "width": None, "height": None}


def compact(b64: str, mime: str) -> tuple[str, str]:
    """Shrinks a picture the game rendered (JPEG, at most MAX_SIDE) when Pillow
    is available; the game falls back to big uncompressed PNGs in rare cases."""
    if not HAVE_PIL or not b64 or (mime == "image/jpeg" and len(b64) < 1_500_000):
        return b64, mime
    try:
        img = Image.open(io.BytesIO(base64.b64decode(b64)))
        img.load()
        w, h = img.size
        if max(w, h) > MAX_SIDE:
            s = MAX_SIDE / max(w, h)
            img = img.resize((max(1, int(w * s)), max(1, int(h * s))), Image.LANCZOS)
        buf = io.BytesIO()
        img.convert("RGB").save(buf, "JPEG", quality=85)
        return base64.b64encode(buf.getvalue()).decode(), "image/jpeg"
    except Exception:  # noqa: BLE001
        return b64, mime
