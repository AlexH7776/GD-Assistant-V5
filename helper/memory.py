"""
Long-term memory for Claude in the editor, kept in the helper's data folder:

- session.json     the Claude Code conversation to resume, so it survives restarts
- chat_log.jsonl   every exchange (time, level, user message, reply), across levels and resets
- memory.md        notes Claude saves with the `remember` tool (preferences, ongoing projects, ...)

When a conversation starts fresh (first run, "new chat", or a resume that failed), the notes and the
last few exchanges are put in front of the user's message so Claude knows what happened before.
"""
from __future__ import annotations

import json
import os
import threading
import time

MAX_NOTES_CHARS = 6000
RECENT_IN_PREAMBLE = 8


def _clip(s: str, n: int) -> str:
    s = " ".join(str(s or "").split())
    return s if len(s) <= n else s[: n - 3] + "..."


class Memory:
    def __init__(self, appdir: str):
        self.dir = appdir
        self.session_path = os.path.join(appdir, "session.json")
        self.log_path = os.path.join(appdir, "chat_log.jsonl")
        self.notes_path = os.path.join(appdir, "memory.md")
        self.lock = threading.Lock()

    # ---------------- session ----------------
    def load_session(self) -> str | None:
        try:
            with open(self.session_path, "r", encoding="utf-8") as f:
                sid = json.load(f).get("session_id")
            return str(sid) if sid else None
        except (OSError, ValueError, AttributeError):
            return None

    def save_session(self, sid: str | None) -> None:
        try:
            if sid:
                with open(self.session_path, "w", encoding="utf-8") as f:
                    json.dump({"session_id": sid, "saved": time.strftime("%Y-%m-%d %H:%M:%S")}, f)
            elif os.path.exists(self.session_path):
                os.remove(self.session_path)
        except OSError:
            pass

    # ---------------- chat log ----------------
    def log_exchange(self, user: str, reply: str, level: str = "", state: str = "done") -> None:
        entry = {"t": time.strftime("%Y-%m-%d %H:%M"), "level": level or "", "user": str(user or ""),
                 "reply": str(reply or ""), "state": state}
        with self.lock:
            try:
                with open(self.log_path, "a", encoding="utf-8") as f:
                    f.write(json.dumps(entry, ensure_ascii=False) + "\n")
            except OSError:
                pass

    def entries(self) -> list[dict]:
        out = []
        try:
            with open(self.log_path, "r", encoding="utf-8") as f:
                for line in f:
                    line = line.strip()
                    if line:
                        try:
                            out.append(json.loads(line))
                        except ValueError:
                            pass
        except OSError:
            pass
        return out

    def search(self, query: str = "", limit: int = 20, offset: int = 0) -> dict:
        all_e = self.entries()
        words = [w for w in str(query or "").lower().split() if w]
        hits = []
        for i, e in enumerate(all_e):
            blob = f"{e.get('level', '')} {e.get('user', '')} {e.get('reply', '')} {e.get('t', '')}".lower()
            if all(w in blob for w in words):
                hits.append((i, e))
        hits.reverse()  # newest first
        limit = max(1, min(int(limit or 20), 100))
        offset = max(0, int(offset or 0))
        page = hits[offset: offset + limit]
        return {"total_chats": len(all_e), "matches": len(hits),
                "chats": [{"n": i, "time": e.get("t"), "level": e.get("level"), "user": _clip(e.get("user"), 1500),
                           "reply": _clip(e.get("reply"), 1500)} for i, e in page],
                **({"more": f"call again with offset={offset + limit}"} if offset + limit < len(hits) else {})}

    # ---------------- notes ----------------
    def notes(self) -> str:
        try:
            with open(self.notes_path, "r", encoding="utf-8") as f:
                return f.read().strip()
        except OSError:
            return ""

    def remember(self, note: str) -> str:
        note = " ".join(str(note or "").split())
        if not note:
            raise ValueError("note is empty")
        with self.lock:
            cur = self.notes()
            lines = [l for l in cur.splitlines() if l.strip()]
            lines.append(f"- [{time.strftime('%Y-%m-%d')}] {note}")
            text = "\n".join(lines)
            while len(text) > MAX_NOTES_CHARS and len(lines) > 1:
                lines.pop(0)
                text = "\n".join(lines)
            with open(self.notes_path, "w", encoding="utf-8") as f:
                f.write(text + "\n")
        return text

    def forget(self, match: str) -> int:
        match = str(match or "").strip().lower()
        if not match:
            raise ValueError("forget needs some text to match")
        with self.lock:
            lines = [l for l in self.notes().splitlines() if l.strip()]
            keep = [l for l in lines if match not in l.lower()]
            with open(self.notes_path, "w", encoding="utf-8") as f:
                f.write("\n".join(keep) + ("\n" if keep else ""))
        return len(lines) - len(keep)

    # ---------------- context for a fresh conversation ----------------
    def preamble(self) -> str:
        notes = self.notes()
        recent = self.entries()[-RECENT_IN_PREAMBLE:]
        if not notes and not recent:
            return ""
        parts = ["[Memory from your earlier chats with this user (kept by the helper across restarts, levels "
                 "and new chats). Use `recall` to search older chats and `remember` to save lasting facts."]
        if notes:
            parts.append("Your saved notes:\n" + notes)
        if recent:
            parts.append("Most recent exchanges (oldest first):")
            for e in recent:
                lvl = f" [{e.get('level')}]" if e.get("level") else ""
                parts.append(f"- {e.get('t', '')}{lvl} user: {_clip(e.get('user'), 300)}\n  you: {_clip(e.get('reply'), 400)}")
        return "\n".join(parts) + "]"
