"""
ARKIS as a bot on Lichess: waits for challenges, takes the ones that fit, challenges other bots itself if it may, and
hands every game to player.Game. The window (window.pyw) starts it; without the window:

    python lichess_bot/bot.py                 with the key the window has kept; "offline" + Enter ends it after the game

It plays several games at once if it may; each has an engine of its own, and they share the PC evenly.

Lichess's rules for bots are kept here (https://lichess.org/api): only challenges, never faster than half a minute, one
question at a time, and challenges of its own half a minute apart, more when the day gets long.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import math
import os
import queue
import random
import sys
import threading
import time
from ctypes import wintypes
from dataclasses import asdict, dataclass, fields
from pathlib import Path

import chess

import lichess
from lichess import Lichess, LichessError, Unreachable
from player import Engine, Game

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent if (HERE.parent / "chess_engine").is_dir() else HERE     # inside the ARKIS project, or on its own
def _default_engine() -> Path:
    manifest = ROOT / "engines" / "SELECTED_PRIME.json"
    if manifest.is_file():
        try:
            exe = Path(json.loads(manifest.read_text(encoding="utf-8"))["exe"])
            if exe.is_file():
                return exe
        except (OSError, KeyError, json.JSONDecodeError):
            pass
    return ROOT / "chess_engine" / "build" / "arkis_engine.exe"


ENGINE = _default_engine()
ENGINE_OPTIONS = HERE / "engine_options.txt"        # further UCI options for the engine, one "Name = value" a line
GAMES = ROOT / "games" / "lichess"
APP_SETTINGS = ROOT / "chess_engine" / "app" / "settings.ini"
FASTEST, SLOWEST, MOST_INCREMENT = 60, 3600, 60     # seconds: 1+0 is the fastest it takes, an hour each the slowest
PACE = 30                                           # seconds between two challenges of its own; as much again for every 50 a day
SAME_AGAIN = 2 * 3600                               # seconds until it asks the same bot again
NEVER = 14 * 24 * 3600                              # ... one that doesn't play other bots at all
POWER = {"quiet": (4, 256), "balanced": (2, 768), "full": (1, None)}    # all games together: one in so many threads, at most so many MB


@dataclass
class Settings:
    rated: bool = False             # also games that count for the rating
    seek: bool = True               # challenges other bots when nobody challenges it
    clock: str = "3+2"              # of its own challenges: minutes + seconds a move
    games: int = 4                  # at once
    threads: int = 0                # for all games together; 0: ARKIS decides, by what the PC can spare
    power: str = "balanced"         # how much of the PC it may take: quiet, balanced or full; on battery always quiet
    level: int = 2500               # its own guess of its strength among Lichess's bots; every game against one corrects it
    engine: str = ""                # another UCI engine instead of ARKIS

    @classmethod
    def load(cls, file: Path) -> "Settings":
        try:
            kept = json.loads(file.read_text(encoding="utf-8"))
            return cls(**{f.name: type(f.default)(kept[f.name]) for f in fields(cls) if f.name in kept})
        except (OSError, ValueError, TypeError):
            return cls()

    def save(self, file: Path):
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(json.dumps(asdict(self), indent=1), encoding="utf-8")


# ---- how much of the PC it takes: what the others leave ----------------------------------------------------------------
def busy_threads(ours: list[Engine], seconds: float = 0.4) -> float:
    """How many of the processor's threads other programs keep busy now. `ours`: ARKIS's engines, which don't count."""
    kernel32, value = ctypes.windll.kernel32, lambda t: t.dwHighDateTime << 32 | t.dwLowDateTime

    def times():
        idle, kernel, user = (wintypes.FILETIME() for _ in range(3))
        kernel32.GetSystemTimes(ctypes.byref(idle), ctypes.byref(kernel), ctypes.byref(user))
        mine = 0
        for engine in ours:
            t = [wintypes.FILETIME() for _ in range(4)]         # begun, ended, kernel, user
            if kernel32.GetProcessTimes(wintypes.HANDLE(int(engine.process._handle)), *(ctypes.byref(x) for x in t)):
                mine += value(t[2]) + value(t[3])
        return value(idle) + mine, value(kernel) + value(user)  # the kernel's time includes the idle time
    a = times()
    time.sleep(seconds)
    free, whole = (y - x for x, y in zip(a, times()))
    return (os.cpu_count() or 1) * max(0.0, 1 - free / max(1, whole))


def spare_threads(ours: list[Engine]) -> int:
    most = os.cpu_count() or 1
    try:                                                             # the app has measured how many threads are best on this PC
        kept = dict(x.split("=", 1) for x in APP_SETTINGS.read_text(encoding="utf-8-sig").splitlines() if "=" in x)
        most = min(most, int(kept.get("threads", 0)) or most)
    except (OSError, ValueError):
        pass
    return max(1, min(most, (os.cpu_count() or 1) - math.ceil(busy_threads(ours) - 0.25)))


def spare_memory() -> int:
    """MB for the table of positions it has seen: a third of what is free, at most a sixteenth of all."""
    class Status(ctypes.Structure):
        _fields_ = [("length", wintypes.DWORD), ("load", wintypes.DWORD)] + [(n, ctypes.c_uint64) for n in ("all", "free", "a", "b", "c", "d", "e")]
    s = Status(length=ctypes.sizeof(Status))
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s))
    return max(16, min(s.all // 16, s.free // 3) >> 20 >> 4 << 4)


def on_battery() -> bool:
    s = (ctypes.c_ubyte * 12)()                                      # Windows' SYSTEM_POWER_STATUS; its first byte: 0 on battery
    return bool(ctypes.windll.kernel32.GetSystemPowerStatus(ctypes.byref(s))) and s[0] == 0


def allowance(power: str, threads: int, memory: int, cpus: int) -> tuple[int, int]:
    """What all games together get of the threads and MB that are there to take, by the power setting."""
    part, most = POWER.get(power, POWER["balanced"])
    return max(1, min(threads, cpus // part)), min(memory, most or memory)


def engine_options() -> dict:
    try:
        lines = [x.partition("=") for x in ENGINE_OPTIONS.read_text(encoding="utf-8").splitlines() if "=" in x and not x.startswith("#")]
    except OSError:
        return {}
    return {name.strip(): value.strip() for name, _, value in lines}


def speed_of(limit: int, increment: int) -> str:
    seconds = limit + 40 * increment
    return "bullet" if seconds < 180 else "blitz" if seconds < 480 else "rapid" if seconds < 1500 else "classical"


class Alone:
    """Lichess tells its events to one program only. taken: another one plays for this account on this PC already."""
    def __init__(self, name: str):
        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        self.kernel.CreateMutexW.restype, self.kernel.CloseHandle.argtypes = ctypes.c_void_p, [ctypes.c_void_p]
        self.handle = self.kernel.CreateMutexW(None, False, "ARKIS.Lichess." + name)
        self.taken = ctypes.get_last_error() == 183             # it existed before

    def close(self):
        self.kernel.CloseHandle(self.handle)


class Bot(threading.Thread):
    """
    tell(kind, value) is called from its threads: "state" and "log" (words), "game" (player.Game.view), "over" (player.Game),
    "me" (the account), "refused" (the key), "offline".
    """
    def __init__(self, api: Lichess, me: dict, settings: Settings, tell, data: Path = lichess.DATA, folder: Path = GAMES, pace: float = PACE):
        super().__init__(daemon=True, name="bot")
        self.api, self.me, self.settings, self.tell_out, self.folder, self.pace = api, me, settings, tell, folder, pace
        self.settings_file, self.log_file, self.shy_file = data / "settings.json", data / "log.txt", data / "leave_alone.json"
        self.challenged: list[float] = []               # when it challenged somebody, today
        self.failures = 0                               # games in a row that broke off here
        self.box: queue.Queue = queue.Queue()
        self.stop = threading.Event()
        self.leaving = False
        self.connected = False
        self.games: dict[str, Game] = {}
        self.engines: dict[str, Engine] = {}            # by game
        self.resting: list[Engine] = []
        self.engines_lock = threading.Lock()
        self.threads = self.memory = 0                  # what all games together may take (threads, MB)
        self.spare = (os.cpu_count() or 1, 0)           # what the PC could give, before the power setting
        self.mode, self.powered, self.powered_at = "balanced", "", -1e9     # the power it goes by, the setting and time of that
        self.coming: dict[str, float] = {}              # challenges it accepted, and when; their games haven't begun yet
        self.mine: tuple[str, float, str] | None = None # a challenge it sent: id, when, to whom
        self.waiting: list[dict] = []                   # challenges that came while its own was open
        self.shy = self._load_shy()                     # bots that didn't want to play, and until when it leaves them alone
        self.bots: list[dict] = []
        self.bots_at = -1e9
        self.next_seek = 0.0
        self.no_bots_until = 0.0                        # Lichess's limit of games against other bots is reached until then
        self.won = self.drawn = self.lost = 0
        self.said_state = ""

    # ---- from the window -------------------------------------------------------------------------------------------------
    def go_offline(self, at_once: bool = False):
        """After the running games; at_once: they are given up."""
        self.box.put(("leave", at_once))

    def give_up(self, game: str):
        self.box.put(("resign", game))

    # ---- its voice ---------------------------------------------------------------------------------------------------------
    def log(self, words: str):
        line = f"{time.strftime('%d %b %H:%M:%S')}  {words}"
        try:
            self.log_file.parent.mkdir(parents=True, exist_ok=True)
            if self.log_file.exists() and self.log_file.stat().st_size > 2_000_000:
                self.log_file.replace(self.log_file.with_suffix(".old.txt"))
            with self.log_file.open("a", encoding="utf-8") as f:
                f.write(line + "\n")
        except OSError:
            pass
        self.tell_out("log", words)

    def _tell(self, kind: str, what):
        self.tell_out(kind, what)
        if kind == "over":
            self.box.put(("over", what))

    def _state(self):
        n = len(self.games)
        if n:
            words = ("Playing." if n == 1 else f"Playing {n} games.") + (f" After {'this game' if n == 1 else 'them'} it goes offline." if self.leaving else "")
        elif not self.connected:
            words = "No connection to Lichess. It keeps trying."
        elif self.coming:
            words = "A game is about to begin."
        elif self.mine:
            words = f"It has asked {self.mine[2]} for a game."
        else:
            words = "Online. It is looking for an opponent." if self.settings.seek else "Online. It waits for someone to challenge it."
        if words != self.said_state:
            self.said_state = words
            self.tell_out("state", words)

    # ---- the loop ------------------------------------------------------------------------------------------------------------
    def run(self):
        alone = Alone(f"{self.api.host}.{self.api.port or ''}.{self.me['id']}")
        if alone.taken:
            alone.close()
            self.log("It is already online in another window on this PC")
            self.tell_out("state", "It is already online in another window.")
            return self.tell_out("offline", None)
        try:
            self.spare = (self.spare[0], spare_memory())
            self._power()
            self.resting.append(self._new_engine())             # before anybody can challenge it
        except OSError as e:
            alone.close()
            self.log(f"The engine doesn't work: {e}")
            self.tell_out("state", "No engine: " + str(e))
            return self.tell_out("offline", None)
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)      # the PC stays awake while it is online
        threading.Thread(target=self._listen, daemon=True).start()
        self.log(f"@{self.me.get('username')} goes online")
        try:
            while not (self.leaving and not self.games and not self.coming):
                try:
                    kind, what = self.box.get(timeout=0.25)
                except queue.Empty:
                    kind, what = None, None
                try:
                    if kind:
                        getattr(self, "_on_" + kind, lambda _: None)(what)
                    self._time_passes()
                except LichessError as e:
                    self.log(f"Lichess: {e}")
                except Unreachable as e:
                    self.log(str(e))
                except Exception as e:                  # one strange message must not end it
                    self.log(f"error: {type(e).__name__}: {e}")
                    time.sleep(1)
                self._state()
        finally:
            self.stop.set()
            engines = [*self.engines.values(), *self.resting]
            for engine in engines:
                engine.send("quit")                     # all at the same time
            for engine in engines:
                engine.close()
            alone.close()
            ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
            self.log("offline")
            self.tell_out("offline", None)

    def _listen(self):
        wait = 1.0
        while not self.stop.is_set():
            try:
                for message in self.api.stream("/api/stream/event", self.stop):
                    if not self.connected:
                        self.connected, wait = True, 1.0
                        self.box.put(("connected", None))
                    if message and message.get("type"):
                        self.box.put((message["type"], message))
            except LichessError as e:
                if e.status in (401, 403):
                    return self.box.put(("refused", str(e)))
                self.box.put(("trouble", str(e)))
                wait = max(wait, self.api.quiet_for + 1)
            except Unreachable:
                pass
            except Exception as e:                      # never online but deaf
                self.box.put(("trouble", f"{type(e).__name__}: {e}"))
            self.connected = False
            self.stop.wait(wait)
            wait = min(60.0, wait * 2)

    def _on_connected(self, _):
        self.next_seek = max(self.next_seek, time.monotonic() + 5)      # games that are still running come first

    def _on_trouble(self, words: str):
        self.log(f"Lichess: {words}")

    def _on_refused(self, words: str):
        self.log(f"Lichess doesn't take the key any more ({words}). Get a new one.")
        self.tell_out("refused", words)
        self._on_leave(False)

    def _on_leave(self, at_once: bool):
        self.leaving = True
        if self.mine:
            self._cancel()
        for c in self.waiting:
            self.api.decline(c["id"], "later")
        self.waiting.clear()
        if at_once:
            self._on_resign(None)

    def _on_resign(self, name: str | None):
        for game in self.games.values():
            if name in (None, game.id):
                game.resign()

    # ---- challenges ------------------------------------------------------------------------------------------------------------
    @property
    def room(self) -> int:
        """How many more games it may begin."""
        return self.settings.games - len(self.games) - len(self.coming)

    def why_not(self, c: dict) -> str | None:
        """Lichess's word for the reason it says no to a challenge; None: it plays."""
        clock, variant = c.get("timeControl") or {}, (c.get("variant") or {}).get("key", "standard")
        if self.leaving:
            return "later"
        if variant == "fromPosition":
            try:
                if not chess.Board(c.get("initialFen", "")).is_valid():
                    return "variant"
            except ValueError:
                return "variant"
        elif variant != "standard":
            return "standard"
        if clock.get("type") != "clock":
            return "timeControl"
        limit, increment = clock.get("limit") or 0, clock.get("increment") or 0
        if limit + 40 * increment < FASTEST:
            return "tooFast"
        if limit > SLOWEST or increment > MOST_INCREMENT:
            return "tooSlow"
        if c.get("rated") and not self.settings.rated:
            return "casual"
        if (c.get("challenger") or {}).get("title") == "BOT" and time.monotonic() < self.no_bots_until:
            return "later"
        return "later" if self.room < 1 else None

    def _on_challenge(self, message: dict):
        c = message["challenge"]
        who = c.get("challenger") or {}
        if who.get("id") == self.me.get("id") or c.get("direction") == "out":
            return
        clock = (c.get("timeControl") or {}).get("show") or (c.get("timeControl") or {}).get("type", "")
        words = f"{who.get('title') + ' ' if who.get('title') else ''}{who.get('name', 'Anonymous')} ({who.get('rating', '?')}) asks for a {'rated' if c.get('rated') else 'friendly'} game, {clock}"
        no = self.why_not(c)
        if no:
            self.log(f"{words}: declined ({no})")
            self.api.decline(c["id"], no)
        elif self.mine and self.room < 2:               # the last place is for whoever is first
            self.waiting.append(c)
        else:
            self.log(f"{words}: accepted")
            self._accept(c)

    def _accept(self, c: dict):
        self.coming[c["id"]] = time.monotonic()
        try:
            self.api.accept(c["id"])
        except LichessError as e:                       # taken back in the meantime, or a limit
            self.coming.pop(c["id"], None)
            self.log(f"Lichess: {e}")
            if e.status == 429:
                self._limit(e)
                if (c.get("challenger") or {}).get("title") != "BOT":
                    self.waiting.append(c)              # right after the pause

    def _limit(self, e: LichessError) -> float:
        """How many seconds Lichess wants it to wait. A bot may play 100 games a day against other bots."""
        limit = e.answer.get("ratelimit")
        seconds = float(limit.get("seconds") or 0) if isinstance(limit, dict) else 0.0
        if e.status == 429 and seconds:
            self.no_bots_until = time.monotonic() + seconds
        return seconds

    def _on_challengeCanceled(self, message: dict):
        self.waiting = [c for c in self.waiting if c["id"] != message["challenge"]["id"]]

    def _on_challengeDeclined(self, message: dict):
        c = message["challenge"]
        if self.mine and c["id"] == self.mine[0]:
            self.log(f"{self.mine[2]} said no: {c.get('declineReason', 'no reason')}")
            self._leave_alone({"later": 3600, "noBot": NEVER}.get(c.get("declineReasonKey"), 24 * 3600))

    def _leave_alone(self, seconds: float):
        self.shy[self.mine[2].lower()] = time.monotonic() + seconds
        self.mine = None
        self._save_shy()

    # Lichess lets it ask 200 a day, so it also remembers over the end of the program who doesn't want to be asked.
    def _load_shy(self) -> dict[str, float]:
        try:
            kept = json.loads(self.shy_file.read_text(encoding="utf-8"))
            return {name: time.monotonic() + until - time.time() for name, until in kept.items() if until > time.time()}
        except (OSError, ValueError, TypeError, AttributeError):
            return {}

    def _save_shy(self):
        now, clock = time.monotonic(), time.time()
        try:
            self.shy_file.parent.mkdir(parents=True, exist_ok=True)
            self.shy_file.write_text(json.dumps({name: round(clock + until - now) for name, until in list(self.shy.items()) if until > now and name}, indent=1), encoding="utf-8")
        except OSError:
            pass

    def ask_again(self):
        """It looks for another kind of game now: who refused the old one may like it. Who never plays bots stays alone."""
        self.shy = {name: until for name, until in list(self.shy.items()) if until > time.monotonic() + NEVER / 2}

    def _cancel(self):
        try:
            self.api.cancel(self.mine[0])
        except LichessError:
            pass                                        # accepted or declined in the meantime

    # ---- games -----------------------------------------------------------------------------------------------------------------
    def _new_engine(self) -> Engine:
        path = Path(self.settings.engine) if self.settings.engine else ENGINE
        if not path.is_file():
            raise OSError(f"there is no engine at {path}")
        return Engine(path, {"Hash": self._hash()})

    def _hash(self) -> int:
        each = max(16, self.memory // max(1, self.settings.games) >> 4 << 4)
        return min(64, each) if self.settings.threads else each

    def _power(self):
        """Looks at the setting and the battery, and sets what all games together may take."""
        self.powered, self.powered_at = self.settings.power, time.monotonic()
        self.mode = "quiet" if on_battery() else self.powered
        before = self.memory
        self.threads, self.memory = allowance(self.mode, *self.spare, os.cpu_count() or 1)
        if self.memory < before:                        # resting engines still hold their larger tables
            with self.engines_lock:
                resting, self.resting = self.resting, []
            for engine in resting:
                engine.close()

    def ponders(self) -> bool:
        """Whether it thinks on the other side's time."""
        return self.mode != "quiet"

    def share(self) -> int:
        """Threads for each game: they share the PC evenly, and one that plays alone has all of it."""
        return max(1, self.threads // max(1, len(self.games)))

    def _on_gameStart(self, message: dict):
        start = message["game"]
        name = start.get("gameId") or start["id"]
        if name in self.games:
            return
        self.coming.pop(name, None)
        if self.mine and self.mine[0] == name:
            self.mine = None
        self.shy[(start.get("opponent") or {}).get("id") or ""] = time.monotonic() + SAME_AGAIN
        self.games[name] = game = Game(self.api, start, self.me["id"], lambda broken: self._engine(name, broken), self.folder, self._tell, self.log, self.share, self.ponders)
        game.start()
        if self.room < 1:
            waiting, self.waiting = self.waiting, []
            if self.mine:
                self._cancel()
                self.mine = None
            for c in waiting:
                self.api.decline(c["id"], "later")

    def _on_gameFinish(self, message: dict):
        game = self.games.get(message["game"].get("gameId") or message["game"].get("id"))
        if game:
            game.finished(message["game"])

    def _on_over(self, game: Game):
        self.games.pop(game.id, None)
        with self.engines_lock:
            engine = self.engines.pop(game.id, None)
            if engine:
                self.resting.append(engine)             # _time_passes closes it if there are more than needed
        mine = {"1-0": 1, "0-1": -1, "1/2-1/2": 0}.get(game.result)
        if mine is not None:
            mine = mine if game.side == chess.WHITE else -mine
            self.won, self.drawn, self.lost = self.won + (mine > 0), self.drawn + (mine == 0), self.lost + (mine < 0)
        words = "not played" if mine is None else "won" if mine > 0 else "lost" if mine < 0 else "a draw"
        self.log(f"Game against {game.name(game.side == chess.BLACK)}: {words} ({game.reason}), {(len(game.board.move_stack) + 1) // 2} moves; it expected {game.right} of {game.guesses} replies")
        self.next_seek = max(self.next_seek, time.monotonic() + 5)
        rating = game.opponent.get("rating")
        if mine is not None and rating and game.opponent.get("title") == "BOT":
            self.settings.level = round(self.settings.level + 48 * ((mine + 1) / 2 - 1 / (1 + 10 ** ((rating - self.settings.level) / 400))))
            self.settings.save(self.settings_file)
        self.failures = self.failures + 1 if game.reason == "unterminated" else 0
        if self.failures >= 2 and not self.leaving:
            self.log("Two games in a row broke off on this side. It goes offline, so that nobody else has to wait")
            self._on_leave(False)
        if game.full and game.full.get("rated"):
            self.me = self.api.account()
        self.tell_out("me", self.me)

    def _engine(self, name: str, broken: Engine | None) -> Engine:
        with self.engines_lock:
            if broken:
                broken.close()
                self.engines.pop(name, None)
            engine = self.engines.pop(name, None) or (self.resting.pop() if self.resting else None)
            others = list(self.engines.values())
        self.spare = (self.settings.threads or spare_threads(others), self.spare[1])
        self._power()
        if not engine or not engine.alive:
            try:
                engine = self._new_engine()
            except OSError as e:                        # once more: the PC may just have been too busy
                self.log(f"the engine didn't start ({e}), trying again")
                engine = self._new_engine()
        engine.set({"Hash": self._hash(), "Threads": self.share(), "Ponder": self.ponders(), **engine_options()})
        self.log(f"ARKIS takes {engine.options.get('Threads', '?')} threads and {engine.options.get('Hash', '?')} MB for this game")
        with self.engines_lock:
            self.engines[name] = engine
        return engine

    # ---- looking for opponents ---------------------------------------------------------------------------------------------------
    def _time_passes(self):
        now = time.monotonic()
        self.coming = {c: since for c, since in self.coming.items() if now < since + 20}
        with self.engines_lock:
            many = self.resting and len(self.engines) + len(self.resting) > max(1, self.settings.games) or self.resting and not self.resting[-1].alive
            extra = self.resting.pop() if many else None
        if extra:
            extra.close()
        if self.games and (now > self.powered_at + 60 or self.powered != self.settings.power):
            self._power()                               # the charger may be out, or the setting changed
        if self.mine and now > self.mine[1] + 22:       # Lichess lets a challenge lapse after 20 seconds
            self.log(f"{self.mine[2]} didn't answer")
            self._cancel()
            self._leave_alone(3600)
        if self.leaving or self.room < 1 or self.mine or not self.connected:
            return
        if self.waiting and not self.api.quiet_for:
            c = self.waiting.pop(0)
            self.log(f"{(c.get('challenger') or {}).get('name')} still waits: accepted")
            return self._accept(c)
        if self.settings.seek and now > self.next_seek and not self.api.quiet_for:
            self.challenged = [t for t in self.challenged if t > now - 24 * 3600]
            self.next_seek = now + self.pace * (1 + len(self.challenged) // 50)
            self._seek(now)

    def _seek(self, now: float):
        minutes, increment = (int(x) for x in self.settings.clock.split("+"))
        speed = speed_of(minutes * 60, increment)
        if now > self.bots_at + 600:
            self.bots, self.bots_at = self.api.online_bots(), now
        playing = {self.me.get("id"), *(g.opponent.get("id") for g in list(self.games.values()))}
        fitting = [(abs(p["rating"] - self.settings.level) + random.uniform(0, 150), b, p["rating"]) for b in self.bots
                   if b.get("id") not in playing and self.shy.get(b.get("id", ""), 0) < now
                   and (p := (b.get("perfs") or {}).get(speed)) and p.get("games", 0) > 20 and not b.get("disabled")]
        if not fitting:
            self.next_seek = now + 300
            return self.log("no other bot to ask right now")
        _, bot, rating = min(fitting, key=lambda x: x[0])
        self.challenged.append(now)
        try:
            c = self.api.challenge(bot["username"], minutes, increment, self.settings.rated)
            self.mine = (c["id"], time.monotonic(), bot["username"])
            self.log(f"asks {bot['username']} ({rating}) for a game, {self.settings.clock}")
        except LichessError as e:
            self.log(f"{bot['username']} can't be asked: {e}")
            seconds = self._limit(e)
            if e.status == 429:                         # ARKIS itself has reached it, or asked too often: a real pause
                self.next_seek = now + max(900, seconds)
                self.log(f"next challenge in {(self.next_seek - now) / 60:.0f} minutes; it can still be challenged")
            else:                                       # the other one has, or doesn't take challenges: somebody else, soon
                self.shy[bot["id"]] = now + (seconds or 24 * 3600)
                self._save_shy()
                self.next_seek = min(self.next_seek, now + 10)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--site", default=lichess.SITE)
    ap.add_argument("--folder", type=Path, help="games, settings and log go here instead (for tests)")
    ap.add_argument("--silence", type=float, default=lichess.SILENCE)
    ap.add_argument("--pace", type=float, default=PACE)
    ap.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", help="change a setting and keep it, such as rated=1 or engine=C:/path/to/engine.exe")
    a = ap.parse_args()
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    key = os.environ.get("LICHESS_BOT_KEY") or lichess.load_key()
    if not key:
        sys.exit("There is no key yet. Open the window \"ARKIS on Lichess\" first.")
    data = a.folder or lichess.DATA
    settings = Settings.load(data / "settings.json")
    for pair in a.set:
        name, value = pair.split("=", 1)
        old = getattr(settings, name)
        setattr(settings, name, value in ("1", "true", "yes") if isinstance(old, bool) else type(old)(value))
    if a.set:
        settings.save(data / "settings.json")
    api = Lichess(key, a.site, a.silence)
    try:
        me = api.account()
    except (LichessError, Unreachable) as e:
        sys.exit(f"Lichess: {e}")
    if me.get("title") != "BOT":
        sys.exit(f"@{me.get('username')} isn't a bot account. Open the window \"ARKIS on Lichess\".")
    ended = threading.Event()

    def tell(kind, value):
        if kind in ("log", "state"):
            print(("" if kind == "log" else "== ") + value, flush=True)
        elif kind == "offline":
            ended.set()
    bot = Bot(api, me, settings, tell, data, a.folder / "games" if a.folder else GAMES, a.pace)
    bot.start()

    def commands():
        for line in sys.stdin:
            if line.strip() in ("offline", "resign"):
                bot.go_offline(line.strip() == "resign")
    threading.Thread(target=commands, daemon=True).start()
    try:
        while not ended.wait(0.5):
            pass
    except KeyboardInterrupt:
        bot.go_offline(True)
        ended.wait(10)


if __name__ == "__main__":
    main()
