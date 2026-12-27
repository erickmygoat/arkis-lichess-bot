"""
The connection to Lichess: its questions and answers, its two streams, and the owner's key.

The key (Lichess calls it a personal access token) is pasted into the window by the owner. It is kept on this PC only,
encrypted by Windows for this Windows user (DPAPI), and never written to the log.

Lichess's rules this file keeps (https://lichess.org/api): one question at a time, a full minute of silence after
"429 too many requests", and an empty line every seven seconds shows that a stream is alive.
"""
from __future__ import annotations

import ctypes
import http.client
import json
import re
import ssl
import threading
import time
from ctypes import wintypes
from pathlib import Path
from urllib.parse import quote, urlencode, urlsplit

HERE = Path(__file__).resolve().parent
DATA = HERE / "data"
KEY_FILE = DATA / "key.bin"
SITE = "https://lichess.org"
SIGN_UP = SITE + "/signup"
NEW_KEY = SITE + "/account/oauth/token/create?scopes[]=bot:play&description=ARKIS+bot"      # "Play bot moves" is all it needs
AGENT = "arkis-chess-bot/1.0"
SILENCE = 60                    # seconds without any question after a 429


# ---- the key ---------------------------------------------------------------------------------------------------------
class _Blob(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("data", ctypes.POINTER(ctypes.c_char))]


def _dpapi(name: str, data: bytes) -> bytes:
    buffer = ctypes.create_string_buffer(data, len(data))
    given, out = _Blob(len(data), ctypes.cast(buffer, ctypes.POINTER(ctypes.c_char))), _Blob()
    call = getattr(ctypes.WinDLL("crypt32", use_last_error=True), name)
    if not call(ctypes.byref(given), None, None, None, None, 1, ctypes.byref(out)):         # 1: never show a dialog
        raise OSError(ctypes.get_last_error(), "Windows could not " + ("encrypt" if name == "CryptProtectData" else "read") + " the key")
    try:
        return ctypes.string_at(out.data, out.size)
    finally:
        free = ctypes.WinDLL("kernel32").LocalFree
        free.argtypes = [ctypes.c_void_p]
        free(out.data)


def looks_like_a_key(text: str) -> bool:
    return bool(re.fullmatch(r"[A-Za-z0-9_]{16,1000}", text))


def save_key(key: str, file: Path = KEY_FILE) -> None:
    file.parent.mkdir(parents=True, exist_ok=True)
    new = file.with_suffix(".new")
    new.write_bytes(_dpapi("CryptProtectData", key.encode()))
    new.replace(file)


def load_key(file: Path = KEY_FILE) -> str | None:
    try:
        return _dpapi("CryptUnprotectData", file.read_bytes()).decode()
    except FileNotFoundError:
        return None


def forget_key(file: Path = KEY_FILE) -> None:
    file.unlink(missing_ok=True)


# ---- questions and answers -------------------------------------------------------------------------------------------
class LichessError(Exception):
    """Lichess said no. `status` is the HTTP number, `answer` its JSON if there was one."""
    def __init__(self, status: int, message: str, answer: dict | None = None):
        super().__init__(message)
        self.status, self.answer = status, answer or {}


class Unreachable(Exception):
    """No answer: no internet, or Lichess is down."""


class Lichess:
    def __init__(self, key: str, site: str = SITE, silence: float = SILENCE):
        self.site, self.silence = site.rstrip("/"), silence
        part = urlsplit(self.site)
        self.host, self.port, self.secure = part.hostname, part.port, part.scheme == "https"
        self._key = key
        self._context = ssl.create_default_context() if self.secure else None
        self._line: http.client.HTTPConnection | None = None
        self._one_at_a_time = threading.Lock()
        self._quiet_until = 0.0
        self.lag = 0.2                      # seconds from sending a move to Lichess's answer, a running average

    def __repr__(self) -> str:              # never the key
        return f"Lichess({self.site})"

    def _connect(self, timeout: float) -> http.client.HTTPConnection:
        if self.secure:
            return http.client.HTTPSConnection(self.host, self.port, timeout=timeout, context=self._context)
        return http.client.HTTPConnection(self.host, self.port, timeout=timeout)

    def _headers(self, **more: str) -> dict:
        return {"Authorization": "Bearer " + self._key, "User-Agent": AGENT, "Accept-Encoding": "identity", **more}

    @property
    def quiet_for(self) -> float:
        """Seconds until we may ask again after a 429."""
        return max(0.0, self._quiet_until - time.monotonic())

    def ask(self, method: str, path: str, form: dict | None = None, timeout: float = 12, accept: str = "application/json"):
        """One question. The answer is its JSON (or a list, for "application/x-ndjson")."""
        body = urlencode(form).encode() if form else (b"" if method == "POST" else None)
        headers = self._headers(Accept=accept)
        if form:
            headers["Content-Type"] = "application/x-www-form-urlencoded"
        with self._one_at_a_time:
            if self.quiet_for:
                raise LichessError(429, f"Lichess asked for a pause; {self.quiet_for:.0f} seconds left")
            for attempt in (1, 2):          # an idle connection may have been closed by the other side: once more on a new one
                fresh = self._line is None
                try:
                    if fresh:
                        self._line = self._connect(timeout)
                        self._line.connect()
                    self._line.sock.settimeout(timeout)
                    self._line.request(method, path, body=body, headers=headers)
                    answer = self._line.getresponse()
                    data = answer.read()
                    if answer.will_close:
                        self._line.close()
                        self._line = None
                    break
                except (OSError, http.client.HTTPException) as e:
                    if self._line:
                        self._line.close()
                    self._line = None
                    if fresh or attempt == 2 or isinstance(e, TimeoutError):
                        raise Unreachable(f"no answer from Lichess ({type(e).__name__})") from None
            if answer.status == 429:
                self._quiet_until = time.monotonic() + self.silence
        text = data.decode("utf-8", "replace")
        if accept == "application/x-ndjson" and answer.status == 200:
            return [json.loads(x) for x in text.splitlines() if x.strip()]
        try:
            result = json.loads(text) if text.strip() else {}
        except ValueError:
            result = {}
        if answer.status >= 400:
            said = result.get("error") if isinstance(result, dict) else None
            raise LichessError(answer.status, said if isinstance(said, str) else json.dumps(said) if said else f"HTTP {answer.status}",
                               result if isinstance(result, dict) else None)
        return result

    # ---- streams: one JSON object a line, for as long as the other side keeps it open --------------------------------
    def stream(self, path: str, stop: threading.Event, alive: float = 20):
        """Yields every message, and None for each sign of life. Ends when the stream does; raises when it could not begin."""
        line = self._connect(12)
        try:
            try:
                line.request("GET", path, headers=self._headers(Accept="application/x-ndjson"))
                answer = line.getresponse()
            except (OSError, http.client.HTTPException) as e:
                raise Unreachable(f"no answer from Lichess ({type(e).__name__})") from None
            if answer.status != 200:
                try:
                    data = answer.read(4000).decode("utf-8", "replace")
                except (OSError, http.client.HTTPException):
                    data = ""                           # cut off in the middle; the number says enough
                if answer.status == 429:
                    self._quiet_until = time.monotonic() + self.silence
                try:
                    said = json.loads(data).get("error")
                except (ValueError, AttributeError):
                    said = None
                raise LichessError(answer.status, said if isinstance(said, str) else f"HTTP {answer.status}")
            line.sock and line.sock.settimeout(alive)       # nothing at all for so long: the line is dead
            while not stop.is_set():
                try:
                    raw = answer.readline()
                except (OSError, http.client.HTTPException, ValueError):
                    return
                if not raw:
                    return
                raw = raw.strip()
                if not raw:
                    yield None
                    continue
                try:
                    yield json.loads(raw)
                except ValueError:
                    continue                                # half a line, cut off by the end of the stream
        finally:
            line.close()

    # ---- the account ---------------------------------------------------------------------------------------------------
    def account(self) -> dict:
        return self.ask("GET", "/api/account")

    def become_a_bot(self) -> None:
        self.ask("POST", "/api/bot/account/upgrade")

    def online_bots(self, count: int = 200) -> list[dict]:
        return self.ask("GET", f"/api/bot/online?nb={count}", accept="application/x-ndjson", timeout=25)

    # ---- challenges ----------------------------------------------------------------------------------------------------
    def accept(self, challenge: str) -> None:
        self.ask("POST", f"/api/challenge/{quote(challenge)}/accept")

    def decline(self, challenge: str, reason: str) -> None:
        self.ask("POST", f"/api/challenge/{quote(challenge)}/decline", {"reason": reason})

    def cancel(self, challenge: str) -> None:
        self.ask("POST", f"/api/challenge/{quote(challenge)}/cancel")

    def challenge(self, name: str, minutes: float, seconds: int, rated: bool) -> dict:
        answer = self.ask("POST", f"/api/challenge/{quote(name)}", {
            "rated": "true" if rated else "false", "clock.limit": int(minutes * 60), "clock.increment": seconds,
            "color": "random", "variant": "standard"})
        return answer.get("challenge", answer)              # an older form of the answer wraps it

    # ---- a game --------------------------------------------------------------------------------------------------------
    def move(self, game: str, move: str) -> None:
        begun = time.monotonic()
        self.ask("POST", f"/api/bot/game/{quote(game)}/move/{move}", timeout=8)
        self.lag += 0.2 * (time.monotonic() - begun - self.lag)

    def answer_draw(self, game: str, yes: bool) -> None:
        self.ask("POST", f"/api/bot/game/{quote(game)}/draw/{'yes' if yes else 'no'}")

    def refuse_takeback(self, game: str) -> None:
        self.ask("POST", f"/api/bot/game/{quote(game)}/takeback/no")

    def claim_victory(self, game: str) -> None:
        self.ask("POST", f"/api/bot/game/{quote(game)}/claim-victory")

    def abort(self, game: str) -> None:
        self.ask("POST", f"/api/bot/game/{quote(game)}/abort")

    def resign(self, game: str) -> None:
        self.ask("POST", f"/api/bot/game/{quote(game)}/resign")
