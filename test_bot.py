"""
Tests of the bot against a stand-in for Lichess on this PC: no internet, no real account. The stand-in keeps Lichess's
rules (https://lichess.org/api) and writes down every one the bot breaks.

    python lichess_bot/test_bot.py              all of them side by side, a bit more than a minute
    python lichess_bot/test_bot.py drops seek   only these
    python lichess_bot/test_bot.py -j 3         three at a time, when the PC has something else to do

The engine is ARKIS, or the UCI engine whose path stands in the environment variable CHESS_ENGINE.
"""
import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

import chess
import chess.engine
import chess.pgn

import bot
import player

HERE = Path(__file__).resolve().parent
ENGINE = Path(os.environ.get("CHESS_ENGINE", bot.ENGINE))
KEY = "test_key_1234567890"
ME = "arkis_test"
QUIET = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS


class Table:
    """A game on the stand-in. The opponent is ARKIS at a low depth, or `moves`; it resigns, leaves or offers a draw when told."""
    def __init__(self, site, name, bot_is, initial=60, increment=0, fen=None, played=(), rated=False, resign=None, leave=None, draw=None, cut=0, delay=0.03, title=None, who="Human"):
        self.site, self.name, self.bot, self.fen, self.rated, self.who = site, name, bot_is, fen, rated, who
        self.resign, self.leave, self.draw, self.cut, self.delay, self.title = resign, leave, draw, cut, delay, title
        self.initial, self.increment = initial * 1000, increment * 1000
        self.board = chess.Board(fen) if fen else chess.Board()
        for m in played:
            self.board.push_uci(m)
        self.clock = {True: self.initial, False: self.initial}
        self.began, self.status, self.winner = time.monotonic(), "started", None
        self.streams, self.offer, self.answers, self.trouble, self.waits, self.lost = [], False, [], {}, [], None
        self.lock = threading.RLock()
        threading.Thread(target=self._opponent, daemon=True).start()

    def ply(self):
        return len(self.board.move_stack)

    def left(self, side):
        runs = self.board.turn == side and self.ply() > 1 and self.status == "started"
        return self.clock[side] - ((time.monotonic() - self.began) * 1000 if runs else 0)

    def state(self):
        s = {"type": "gameState", "moves": " ".join(m.uci() for m in self.board.move_stack), "wtime": max(0, int(self.clock[True])), "btime": max(0, int(self.clock[False])),
             "winc": self.increment, "binc": self.increment, "status": self.status}
        if self.winner is not None:
            s["winner"] = "white" if self.winner else "black"
        if self.offer:
            s["bdraw" if self.bot else "wdraw"] = True
        return s

    def full(self):
        me, other = {"id": ME, "name": "ARKIS_test", "title": "BOT", "rating": 1500, "provisional": True}, {"id": self.who.lower(), "name": self.who, "title": self.title, "rating": 1601}
        return {"type": "gameFull", "id": self.name, "variant": {"key": "fromPosition" if self.fen else "standard"}, "speed": "bullet", "perf": {"name": "Bullet"}, "rated": self.rated,
                "createdAt": int(time.time() * 1000), "white": me if self.bot else other, "black": other if self.bot else me, "initialFen": self.fen or "startpos",
                "clock": {"initial": self.initial, "increment": self.increment}, "state": self.state()}

    def start(self):
        return {"type": "gameStart", "game": {"gameId": self.name, "fullId": self.name + "abcd", "id": self.name, "fen": self.board.fen(), "color": "white" if self.bot else "black",
                                              "isMyTurn": self.board.turn == self.bot, "secondsLeft": max(0, int(self.left(self.bot) / 1000)), "opponent": {"id": self.who.lower(), "username": self.who}}}

    def tell(self, what):
        for q in list(self.streams):
            q.put(what)

    def push(self, move, side):
        with self.lock:
            left = self.left(side)
            if left <= 0:
                self.end("outoftime", not side)
                return "Not your turn, or game already over"
            if side == self.bot:
                self.waits.append(self.clock[side] - left)
            self.clock[side] = left + (self.increment if self.ply() > 1 else 0)
            self.board.push(move)
            self.began, self.offer = time.monotonic(), False
            o = self.board.outcome(claim_draw=True)
            if o:
                self.end("mate" if o.termination == chess.Termination.CHECKMATE else "draw", o.winner)
            else:
                self.tell(self.state())
                if self.cut and self.ply() % self.cut == 0:
                    self.tell("cut")

    def end(self, status, winner):
        with self.lock:
            if self.status != "started":
                return
            self.status, self.winner = status, winner
            self.tell(self.state())
            self.tell("cut")
            self.site.event({"type": "gameFinish", "game": {**self.start()["game"], "status": {"name": status}, "winner": None if winner is None else "white" if winner else "black", "ratingDiff": 5}})

    def _opponent(self):
        engine = chess.engine.SimpleEngine.popen_uci(str(ENGINE), creationflags=QUIET)
        engine.configure({k: v for k, v in {"Hash": 16, **bot.engine_options()}.items() if k in engine.options})
        try:
            while self.status == "started" and not self.site.closed:
                time.sleep(self.delay)
                if self.left(self.bot) <= 0:
                    self.end("outoftime", not self.bot)
                if self.resign is not None and self.ply() >= self.resign and self.board.turn == self.bot:
                    time.sleep(0.15)                        # in the middle of ARKIS's thinking
                    return self.end("resign", self.bot)
                if self.draw and self.ply() in self.draw and self.board.turn == self.bot:
                    self.draw = [x for x in self.draw if x != self.ply()]
                    self.offer = True
                    self.tell(self.state())
                if self.board.turn == self.bot or self.status != "started":
                    continue
                if self.leave is not None and self.ply() >= self.leave:
                    self.tell({"type": "opponentGone", "gone": True, "claimWinInSeconds": 2})
                    self.gone_at = time.monotonic()
                    while self.status == "started" and not self.site.closed:
                        time.sleep(0.1)
                    return
                self.push(engine.play(self.board, chess.engine.Limit(depth=5)).move, not self.bot)
        finally:
            engine.close()


class Site:
    def __init__(self, latency=0.0, running=(), bots=(), limit=False, start_delay=0.0):
        self.latency, self.bots, self.limit, self.start_delay = latency, bots, limit, start_delay
        self.most = 0                                   # games at the same time
        self.broken = 0                                 # so many times the event stream answers with half an error page
        self.tables, self.challenges, self.wrong, self.declined, self.asked, self.posts = {}, {}, [], {}, [], []
        self.stream, self.open, self.silent_until, self.closed, self.event_streams = None, 0, 0.0, False, 0
        self.lock = threading.RLock()
        for name, how in running:
            self.tables[name] = Table(self, name, **how)
        site = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def answer(self, code, what):
                data = (json.dumps(what) if not isinstance(what, str) else what).encode()
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def allowed(self):
                if self.headers.get("Authorization") != "Bearer " + KEY:
                    self.answer(401, {"error": "No such token"})
                    return False
                if not self.headers.get("User-Agent"):
                    site.wrong.append("no User-Agent")
                if time.monotonic() < site.silent_until:
                    site.wrong.append(f"asked {self.path} during the silence after a 429")
                return True

            def flow(self, q, first, end):
                self.send_response(200)
                self.send_header("Content-Type", "application/x-ndjson")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()

                def put(what):
                    data = b"\n" if what is None else json.dumps(what).encode() + b"\n"
                    self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")
                try:
                    for x in first:
                        put(x)
                    while not site.closed:
                        try:
                            what = q.get(timeout=1)
                        except queue.Empty:
                            what = None
                        if what == "cut":
                            break
                        put(what)
                    self.wfile.write(b"0\r\n\r\n")
                except OSError:
                    pass
                self.close_connection = True
                end()

            def do_GET(self):
                if not self.allowed():
                    return
                path = urlsplit(self.path).path
                if path == "/api/stream/event":
                    if site.broken:
                        site.broken -= 1
                        self.wfile.write(b"HTTP/1.1 502 Bad Gateway\r\nTransfer-Encoding: chunked\r\n\r\n100\r\n<html>half a page")
                        self.close_connection = True
                        return
                    with site.lock:
                        if site.stream:
                            site.stream.put("cut")
                        q = site.stream = queue.Queue()
                        site.event_streams += 1
                        first = [{"type": "challenge", "challenge": c} for c in site.challenges.values()] + [t.start() for t in site.tables.values() if t.status == "started"]
                    self.flow(q, first, lambda: None)
                elif path.startswith("/api/bot/game/stream/"):
                    t = site.tables.get(path.split("/")[-1])
                    if not t:
                        return self.answer(404, {"error": "Not found"})
                    with t.lock:
                        q = queue.Queue()
                        if t.status != "started":
                            q.put("cut")
                        t.streams.append(q)
                        first = [t.full()]
                    self.flow(q, first, lambda: t.streams.remove(q))
                else:
                    with site.lock:
                        site.open += 1
                        if site.open > 1:
                            site.wrong.append("two questions at once")
                    time.sleep(site.latency)
                    with site.lock:
                        site.open -= 1
                    if path == "/api/account":
                        self.answer(200, {"id": ME, "username": "ARKIS_test", "title": "BOT", "count": {"all": 3}, "perfs": {"blitz": {"rating": 1500, "games": 0}}})
                    elif path == "/api/bot/online":
                        self.answer(200, "\n".join(json.dumps({"id": b.lower(), "username": b, "title": "BOT", "perfs": {"blitz": {"rating": 2500 - 250 * i, "games": 100}}}) for i, b in enumerate(site.bots)))
                    else:
                        site.wrong.append(f"unknown question GET {self.path}")
                        self.answer(404, {"error": "Not found"})

            def do_POST(self):
                form = {k: v[0] for k, v in parse_qs(self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode()).items()}
                if not self.allowed():
                    return
                with site.lock:
                    site.open += 1
                    if site.open > 1:
                        site.wrong.append("two questions at once")
                    site.posts.append(self.path)
                time.sleep(site.latency)
                with site.lock:
                    site.open -= 1
                code, what = site.post(self.path.strip("/").split("/"), form)
                if code == "lost":
                    self.connection.close()                 # done, but the answer gets lost on its way
                    self.close_connection = True
                    return
                self.answer(code, what)

        class Server(ThreadingHTTPServer):
            daemon_threads = True

            def handle_error(self, *a):
                pass
        self.server = Server(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def event(self, what):
        with self.lock:
            if self.stream:
                self.stream.put(what)

    def ask(self, name, plays=None, limit=60, increment=0, kind="clock", variant="standard", rated=False, fen=None, title=None):
        c = {"id": name, "challenger": {"id": "human", "name": "Human", "title": title, "rating": 1601}, "destUser": {"id": ME, "name": "ARKIS_test"}, "variant": {"key": variant}, "rated": rated,
             "timeControl": {"type": kind, "limit": limit, "increment": increment, "show": f"{limit // 60}+{increment}"} if kind == "clock" else {"type": kind}, "direction": "in"}
        if fen:
            c["initialFen"] = fen
        c["_plays"] = plays or {}
        self.challenges[name] = c
        self.event({"type": "challenge", "challenge": {k: v for k, v in c.items() if k != "_plays"}})

    def begin(self, name, **how):
        self.tables[name] = t = Table(self, name, **how)
        self.most = max(self.most, sum(x.status == "started" for x in self.tables.values()))
        self.event(t.start())

    def post(self, path, form):
        if path[:2] == ["api", "challenge"] and len(path) == 4:
            name, what = path[2:]
            c = self.challenges.pop(name, None)
            if what == "cancel":
                self.asked.append(("cancel", name))
                return 200, {"ok": True}
            if not c:
                return 404, {"error": "Challenge not found"}
            if what == "decline":
                self.declined[name] = form.get("reason")
            elif what == "accept" and self.limit and c["challenger"].get("title") == "BOT":
                self.silent_until = time.monotonic() + 1.9
                return 429, {"error": "You played 100 games against other bots today, please wait before challenging another bot.", "ratelimit": {"key": "bot.vsBot.day", "seconds": 7200}}
            elif what == "accept":
                clock = c["timeControl"]
                how = {"bot_is": True, "initial": clock["limit"], "increment": clock["increment"], "fen": c.get("initialFen"), **c["_plays"]}
                threading.Timer(self.start_delay, lambda: self.begin(name, **how)).start() if self.start_delay else self.begin(name, **how)
            return 200, {"ok": True}
        if path[:2] == ["api", "challenge"]:
            who, name = path[2], f"mine{len(self.asked):04}"
            self.asked.append((who, dict(form)))
            if self.limit:
                self.silent_until = time.monotonic() + 1.9
                return 429, {"error": "You played 100 games against other bots today, please wait before challenging another bot.", "ratelimit": {"key": "bot.vsBot.day", "seconds": 7200}}
            if form.get("clock.limit") != "180" or form.get("clock.increment") != "2" or form.get("variant") != "standard":
                self.wrong.append(f"strange challenge {form}")
            c = {"id": name, "challenger": {"id": ME, "name": "ARKIS_test"}, "destUser": {"id": who.lower(), "name": who}, "variant": {"key": "standard"}, "rated": False,
                 "timeControl": {"type": "clock", "limit": 180, "increment": 2, "show": "3+2"}, "direction": "out"}
            self.event({"type": "challenge", "challenge": c})
            if who == "Refuser":
                self.event({"type": "challengeDeclined", "challenge": {**c, "declineReason": "This is not the right time for me, please ask again later.", "declineReasonKey": "later"}})
            elif who.startswith("Player"):
                threading.Timer(0.5, lambda: self.begin(name, bot_is=False, initial=180, increment=2, resign=7 if who == "Player" else 15, title="BOT", who=who)).start()
            return 200, c
        t = self.tables.get(path[3]) if path[:3] == ["api", "bot", "game"] else None
        if not t:
            self.wrong.append(f"unknown question POST /{'/'.join(path)}")
            return 404, {"error": "Not found"}
        what = path[4]
        if what == "move":
            trouble = t.trouble.pop(t.ply(), None)
            if trouble == 500:
                return 500, {"error": "Internal server error"}
            if trouble == 429:
                self.silent_until = time.monotonic() + 1.9
                return 429, {"error": "Too many requests"}
            if trouble == 400:
                return 400, {"error": "Piece on e2 cannot move to e4"}
            with t.lock:
                if path[5] == t.lost:                       # it can't know that this move arrived
                    t.lost = None
                    return 400, {"error": "Not your turn, or game already over"}
                if t.status != "started" or t.board.turn != t.bot:
                    if not (self.posts[-2:] and self.posts[-1] == self.posts[-2]) and t.status == "started":
                        self.wrong.append(f"moved out of turn: {path[5]}")
                    return 400, {"error": "Not your turn, or game already over"}
                move = chess.Move.from_uci(path[5])
                if not t.board.is_legal(move):
                    self.wrong.append(f"illegal move {path[5]} in {t.board.fen()}")
                    return 400, {"error": "illegal"}
                said = t.push(move, t.bot)
            t.lost = path[5] if trouble == "lost" else None
            return ("lost", None) if trouble == "lost" else (400, {"error": said}) if said else (200, {"ok": True})
        if what == "draw":
            t.answers.append(path[5])
            if path[5] == "yes" and t.offer:
                t.end("draw", None)
        elif what == "claim-victory":
            if time.monotonic() < t.gone_at + 2:
                return 400, {"error": "too early"}
            t.end("timeout", t.bot)
        elif what == "resign":
            t.end("resign", not t.bot)
        elif what == "abort":
            t.end("aborted", None)
        elif what != "takeback":
            self.wrong.append(f"unknown question {what}")
        return 200, {"ok": True}


class Run:
    """The bot as a program of its own, against one stand-in."""
    def __init__(self, site, *settings, key=KEY):
        self.site, self.lines = site, []
        self.folder = Path(tempfile.mkdtemp(prefix="arkis_bot_"))
        sets = [x for s in ("threads=1", "seek=0", "games=1", f"engine={ENGINE}", *settings) for x in ("--set", s)]
        self.p = subprocess.Popen([sys.executable, str(HERE / "bot.py"), "--site", site.url, "--folder", str(self.folder), "--silence", "2", "--pace", "2", *sets], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, encoding="utf-8", env={**os.environ, "LICHESS_BOT_KEY": key}, creationflags=QUIET)
        threading.Thread(target=lambda: self.lines.extend(x.rstrip() for x in self.p.stdout), daemon=True).start()

    def until(self, true, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if true():
                return True
            if self.p.poll() is not None:
                break
            time.sleep(0.05)
        return bool(true())

    def says(self, words):
        return any(words in x for x in self.lines)

    def end(self, words="offline", seconds=20):
        if self.p.poll() is None:
            self.p.stdin.write(words + "\n")
            self.p.stdin.flush()
        try:
            self.p.wait(seconds)
            fine = True
        except subprocess.TimeoutExpired:
            self.p.kill()
            fine = False
        time.sleep(0.2)
        self.site.closed = True
        return fine and self.p.returncode == 0

    def games(self):
        out = []
        for f in sorted((self.folder / "games").glob("*.pgn")):
            with f.open(encoding="utf-8") as h:
                out.append(chess.pgn.read_game(h))
        return out


def online(r):
    assert r.until(lambda: r.site.stream, 20), "it never went online"


# ---- the tests: each returns (what it saw, {what must be true: whether it is}) ----------------------------------------------
def whole_game():
    s = Site(latency=0.1)
    r = Run(s)
    online(r)
    s.ask("whole001", {"bot_is": True})
    r.until(lambda: "whole001" in s.tables, 10)
    t = s.tables["whole001"]
    r.until(lambda: t.status != "started", 130)
    left = t.left(True) / 1000
    fine = r.end()
    g = r.games()
    marks = sum("%eval" in n.comment and "%clk" in n.comment for n in g[0].mainline()) if g else 0
    return f"{t.status}, {t.ply()} half moves, {left:.1f} s left, {marks} moves with score and clock; {next((x for x in r.lines if 'Game against' in x), '')}", {
        "saved to the last move": bool(g) and len(list(g[0].mainline())) == t.ply(), "not lost on time": t.status != "outoftime" or t.winner is True, "saved": len(g) == 1 and g[0].headers["Result"] == t.board.result(claim_draw=True) or t.status == "outoftime",
        "scores and clocks kept": marks > 5, "guesses replies": r.says("it expected") and not r.says("expected 0 of"), "ends when told": fine, "longest wait under 8 s": max(t.waits) < 8000}


def drops():
    s = Site()
    r = Run(s)
    online(r)
    s.ask("drops001", {"bot_is": False, "cut": 5, "resign": 41})
    r.until(lambda: "drops001" in s.tables, 10)
    t = s.tables["drops001"]
    r.until(lambda: t.ply() > 12, 40)
    s.broken = 2
    s.stream.put("cut")
    r.until(lambda: t.status != "started", 80)
    r.until(lambda: s.event_streams > 1, 10)
    fine = r.end()
    return f"{t.status}, {t.ply()} half moves, {t.left(False) / 1000:.1f} s left, {s.event_streams} event streams", {
        "played on": t.status == "resign" and t.ply() >= 41, "came back online": s.event_streams > 1, "saved": len(r.games()) == 1, "ends when told": fine}


def bad_answers():
    s = Site()
    r = Run(s)
    online(r)
    s.ask("badan001", {"bot_is": True, "resign": 33})
    r.until(lambda: "badan001" in s.tables, 10)
    t = s.tables["badan001"]
    t.trouble.update({6: 500, 12: 429, 18: "lost", 24: 400})
    r.until(lambda: t.status != "started", 80)
    fine = r.end()
    return f"{t.status}, {t.ply()} half moves, troubles left {t.trouble}", {"played on": t.status == "resign" and t.ply() >= 33 and not t.trouble, "ends when told": fine}


def challenges():
    s = Site()
    r = Run(s)
    online(r)
    for name, how in {"varian01": {"variant": "atomic"}, "days0001": {"kind": "correspondence"}, "unlimi01": {"kind": "unlimited"}, "fast0001": {"limit": 30}, "slow0001": {"limit": 7200},
                      "rated001": {"rated": True}, "badfen01": {"variant": "fromPosition", "fen": "8/8/8/8/8/8/8/8 w - - 0 1"}}.items():
        s.ask(name, **how)
    r.until(lambda: len(s.declined) == 7, 15)
    s.ask("good0001", {"bot_is": True, "resign": 14})
    r.until(lambda: "good0001" in s.tables, 10)
    s.ask("while001")
    r.until(lambda: "while001" in s.declined, 10)
    r.until(lambda: s.tables["good0001"].status != "started", 40)
    fine = r.end()
    want = {"varian01": "standard", "days0001": "timeControl", "unlimi01": "timeControl", "fast0001": "tooFast", "slow0001": "tooSlow", "rated001": "casual", "badfen01": "variant", "while001": "later"}
    return str(s.declined), {"the right reasons": s.declined == want, "took the good one": "good0001" in s.tables, "ends when told": fine}


def two_in_a_row():
    s = Site()
    r = Run(s, "rated=1")
    online(r)
    s.ask("first001", {"bot_is": False, "resign": 9}, rated=True)
    r.until(lambda: "first001" in s.tables and s.tables["first001"].status != "started", 40)
    r.until(lambda: r.says("Game against"), 10)
    s.ask("secon001", {"bot_is": True, "resign": 12})
    r.until(lambda: "secon001" in s.tables and s.tables["secon001"].status != "started", 40)
    r.until(lambda: len(r.games()) == 2, 5)
    fine = r.end()
    return f"{len(r.games())} games", {"both won": sorted(g.headers["Result"] for g in r.games()) == ["0-1", "1-0"], "ends when told": fine}


def draws():
    s = Site()
    r = Run(s)
    online(r)
    rook_up = "r5k1/5pp1/7p/8/8/7P/5PP1/3RR1K1 w - - 0 45"
    s.ask("lost0001", {"bot_is": False, "draw": [3, 5, 7]}, variant="fromPosition", fen=rook_up)
    r.until(lambda: "lost0001" in s.tables and s.tables["lost0001"].status != "started", 40)
    r.until(lambda: r.says("Game against"), 10)
    s.ask("winni001", {"bot_is": True, "draw": [2, 4], "resign": 8}, variant="fromPosition", fen=rook_up)
    r.until(lambda: "winni001" in s.tables and s.tables["winni001"].status != "started", 40)
    fine = r.end()
    a, b = s.tables["lost0001"], s.tables.get("winni001")
    return f"losing: {a.answers} {a.status}; winning: {b and b.answers} {b and b.status}", {
        "takes a draw when losing": a.status == "draw", "refuses one when winning": bool(b and b.answers and "yes" not in b.answers and b.status in ("resign", "mate")), "ends when told": fine}


def gone():
    s = Site()
    r = Run(s)
    online(r)
    s.ask("gone0001", {"bot_is": True, "leave": 7})
    r.until(lambda: "gone0001" in s.tables and s.tables["gone0001"].status != "started", 40)
    fine = r.end()
    t = s.tables["gone0001"]
    return f"{t.status} after {time.monotonic() - t.gone_at:.1f} s", {"claimed the win": t.status == "timeout" and t.winner is True, "ends when told": fine}


def seek():
    s = Site(bots=("Refuser", "Sleeper", "Player"))
    r = Run(s, "seek=1", "clock=3+2")
    online(r)
    r.until(lambda: any(t.status != "started" for t in s.tables.values()), 75)
    r.until(lambda: r.says("Game against"), 10)
    fine = r.end()
    names = [x[0] for x in s.asked]
    level = json.loads((r.folder / "settings.json").read_text(encoding="utf-8"))["level"]
    kept = json.loads((r.folder / "leave_alone.json").read_text(encoding="utf-8"))
    return f"asked {names}, own level now {level}", {
        "asked one after the other, nobody twice": names[:4] == ["Refuser", "Sleeper", "cancel", "Player"], "found a game": len(s.tables) >= 1,
        "remembers who said no": {"refuser", "sleeper"} <= set(kept) and all(1800 < until - time.time() < 3700 for name, until in kept.items() if name != "player"), "ends when told": fine}


def day_limit():
    s = Site(bots=("Other", "Another"), limit=True)
    r = Run(s, "seek=1", "clock=3+2")
    online(r)
    r.until(lambda: s.asked, 15)
    time.sleep(7)                                           # its pace here is a question every two seconds
    fine = r.end()
    return f"asked {[x[0] for x in s.asked]}", {"doesn't ask again": len(s.asked) == 1, "says so": r.says("next challenge in 120 minutes"), "ends when told": fine}


def bot_limit():
    s = Site(limit=True)
    r = Run(s)
    online(r)
    s.ask("abot0001", title="BOT")
    r.until(lambda: r.says("100 games"), 10)
    s.ask("human001", {"resign": 6})                        # in the middle of the pause
    r.until(lambda: "human001" in s.tables and s.tables["human001"].status != "started", 30)
    r.until(lambda: r.says("Game against"), 10)
    s.ask("abot0002", title="BOT")
    r.until(lambda: "abot0002" in s.declined, 10)
    fine = r.end()
    return str(s.declined), {"plays the human after the pause": "human001" in s.tables, "no more bots today": s.declined.get("abot0002") == "later", "ends when told": fine}


def leaves_late():
    s = Site(start_delay=1.0)
    r = Run(s)
    online(r)
    s.ask("late0001", {"resign": 8})
    r.until(lambda: r.says("accepted"), 10)
    fine = r.end(seconds=40)                                # told to leave before the game has begun
    t = s.tables.get("late0001")
    return t and f"{t.status}, {t.ply()} half moves", {"played the game it had accepted": bool(t) and t.status == "resign" and t.ply() >= 8, "ends when told": fine}


def same_state():
    class Nobody:                                           # takes the place of Lichess and of the engine
        lag, quiet_for, said = 0.1, 0.0, []

        def __getattr__(self, name):
            return lambda *a, **k: self.said.append((name, *a))
    nobody = Nobody()
    g = player.Game(nobody, {"gameId": "castled1"}, ME, None, Path("."), lambda *a: None, lambda words: None)
    g.engine = nobody
    state = {"type": "gameState", "moves": "e2e4 e7e5 g1f3 b8c6 f1c4 g8f6 e1h1 f8c5", "wtime": 20000, "btime": 20000, "winc": 0, "binc": 0, "status": "started"}
    g._message({"type": "gameFull", "id": "castled1", "white": {"id": ME}, "black": {"id": "human"}, "initialFen": chess.STARTING_FEN, "clock": {"initial": 20000, "increment": 0}, "state": state}, 0.0)
    g.turn_began -= 15
    g._message({**state, "bdraw": True}, 0.0)
    searches = [x for x in nobody.said if x[0] == "send" and str(x[1]).startswith("go ")]
    return f"{g.left():.1f} s left, {len(searches)} search", {"the clock goes on after a draw offer": 4.5 < g.left() < 5.5, "it goes on thinking": len(searches) == 1, "castled": g.board.king(True) == chess.G1}


def no_clock():
    class Nobody:
        lag, quiet_for, said = 0.1, 0.0, []

        def __getattr__(self, name):
            return lambda *a, **k: self.said.append((name, *a))
    nobody, seen = Nobody(), {}
    g = player.Game(nobody, {"gameId": "noclock1"}, ME, None, Path("."), lambda *a: None, lambda words: None)
    g.engine = nobody
    state = {"type": "gameState", "moves": "e2e4 e7e5", "wtime": 2 ** 31 - 1, "btime": 2 ** 31 - 1, "winc": 0, "binc": 0, "status": "started"}
    g._message({"type": "gameFull", "id": "noclock1", "white": {"id": ME}, "black": {"aiLevel": 8}, "initialFen": "startpos", "state": state}, 0.0)
    think = f"go movetime {player.LONGEST * 1000}"
    info = lambda move, score="cp 20": g._engine_said(nobody, f"info depth 9 score {score} nodes 100 nps 100 pv {move} b8c6")

    def when(name, thought, since):                         # it has thought for so long, and liked this move for so long
        nobody.said.clear()
        g.search.begun, g.search.since, g.search.stopped = (now := time.monotonic()) - thought, now - since, None
        g._time_passes()
        seen[name] = any(x[:2] == ("send", "stop") for x in nobody.said)
    asked = [x[1] for x in nobody.said if x[0] == "send" and str(x[1]).startswith("go ")]
    info("g1f3")
    when("clear, too early", 4.5, 4.4)
    when("clear", 5.5, 5.4)
    when("changed its mind", 20, 10)
    since = g.search.since
    info("g1f3")
    same = g.search.since == since                          # the same move again doesn't count as a change
    when("settled again", 42, 32)
    info("f1c4", "mate 3")
    changed = g.search.since > since
    when("sees a mate", 2, 1.8)
    return str({k: "moves" if v else "thinks on" for k, v in seen.items()}), {
        "asks for the longest time": asked == [think], "decides itself": list(seen.values()) == [False, True, False, True, True], "knows when it changed its mind": same and changed}


def several():
    s = Site()
    r = Run(s, "games=3", "threads=6")
    online(r)
    for i in range(5):
        s.ask(f"many{i:04}", {"bot_is": bool(i % 2), "resign": 16 + 4 * i})
    r.until(lambda: len(s.declined) == 2 and len(s.tables) == 3, 15)
    first = dict(s.declined)
    r.until(lambda: s.tables["many0000"].status != "started" and r.says("Game against"), 40)
    s.ask("more0001", {"bot_is": True, "resign": 8})            # a place is free again
    r.until(lambda: len(s.tables) == 4 and all(t.status != "started" for t in s.tables.values()), 70)
    r.until(lambda: len(r.games()) == 4, 10)
    fine = r.end()
    shares = {x.split()[2] for x in r.lines if "ARKIS takes" in x}
    most = bot.allowance("quiet" if bot.on_battery() else "balanced", 6, 0, os.cpu_count() or 1)[0]
    return f"{s.most} at once, declined {first}, {len(r.games())} saved, threads a game {sorted(shares)}", {
        "three at once, not more": s.most == 3, "two declined": first == {"many0003": "later", "many0004": "later"}, "all played and won": all(t.status == "resign" and t.winner == t.bot for t in s.tables.values()),
        "all saved": len(r.games()) == 4, "they share the threads": shares <= {str(max(1, most // n)) for n in (1, 2, 3)} and str(max(1, most // 3)) in shares, "ends when told": fine}


def power():
    got = [bot.allowance(p, 24, 2048, 24) for p in ("quiet", "balanced", "full")]
    return f"threads and MB: {got}", {"a quarter, half, all": got == [(6, 256), (12, 768), (24, 2048)],
                                      "never more than is spare": bot.allowance("balanced", 3, 100, 24) == (3, 100), "one thread at least": bot.allowance("quiet", 1, 64, 2) == (1, 64)}


def seek_more():
    s = Site(bots=("Player1", "Player2", "Player3"))
    r = Run(s, "seek=1", "clock=3+2", "games=2")
    online(r)
    r.until(lambda: len(s.tables) >= 3 and sum(t.status != "started" for t in s.tables.values()) >= 2, 90)
    fine = r.end(seconds=60)
    names = [x[0] for x in s.asked]
    return f"{s.most} at once, asked {names}", {"two at once": s.most == 2, "three different ones": names[:3] == ["Player1", "Player2", "Player3"] and len(names) == 3, "ends when told": fine}


def twice():
    s = Site()
    r = Run(s)
    online(r)
    other = Run(s)
    other.until(lambda: other.p.poll() is not None, 15)
    fine = r.end()
    return str(other.lines[-1:]), {"the second one steps back": other.p.poll() is not None and other.says("already online"), "the first one stays": s.event_streams == 1, "ends when told": fine}


def resume():
    opening = "e2e4 e7e5 g1f3 b8c6 f1b5 a7a6 b5a4 g8f6 e1g1 f8e7".split()
    s = Site(running=[("resum001", dict(bot_is=True, played=opening, resign=26)), ("resum002", dict(bot_is=False, played=opening[:9], resign=25))])
    r = Run(s)
    online(r)
    r.until(lambda: all(t.status != "started" for t in s.tables.values()), 70)
    r.until(lambda: len(r.games()) == 2, 5)
    fine = r.end()
    return " / ".join(f"{t.status} {t.ply()}" for t in s.tables.values()), {"both went on and were won": all(t.status == "resign" and t.winner == t.bot for t in s.tables.values()), "both saved": len(r.games()) == 2,
                                                                          "ends when told": fine}


def dead_engine():
    s = Site()
    r = Run(s)
    online(r)
    s.ask("dead0001", {"bot_is": True, "resign": 40})
    r.until(lambda: "dead0001" in s.tables, 10)
    t = s.tables["dead0001"]
    killed = 0
    for ply in (8, 9, 17, 25):
        r.until(lambda: t.ply() >= ply, 30)
        out = subprocess.run(["powershell", "-NoProfile", "-Command", f"Get-CimInstance Win32_Process -Filter \"ParentProcessId={r.p.pid} and Name='{ENGINE.name}'\" | ForEach-Object {{ Stop-Process -Id $_.ProcessId -Force; 'killed' }}"],
                             capture_output=True, text=True, creationflags=QUIET).stdout
        killed += out.count("killed")
    r.until(lambda: t.status != "started", 60)
    fine = r.end()
    return f"killed {killed} times, {t.status}, {t.ply()} half moves", {"played on": killed >= 3 and t.status == "resign" and t.ply() >= 40, "ends when told": fine}


def no_engine():
    s = Site()
    r = Run(s, "engine=C:/nowhere/engine.exe")
    r.until(lambda: r.p.poll() is not None, 15)
    return str(r.lines[-1:]), {"says so": r.says("there is no engine at"), "never went online": s.event_streams == 0, "ended": r.p.poll() == 0}


def told_to_stop():
    s = Site()
    r = Run(s)
    online(r)
    s.ask("stop0001", {"bot_is": True})
    r.until(lambda: "stop0001" in s.tables and s.tables["stop0001"].ply() > 6, 30)
    fine = r.end("resign")
    return s.tables["stop0001"].status, {"gave the game up": s.tables["stop0001"].status == "resign" and s.tables["stop0001"].winner is False, "ends when told": fine}


def wrong_key():
    s = Site()
    r = Run(s, key="another_key_123456789")
    r.until(lambda: r.p.poll() is not None, 15)
    return str(r.lines), {"says so and ends": r.p.poll() is not None and r.says("No such token") and not r.says("Traceback")}


TESTS = [whole_game, drops, bad_answers, challenges, two_in_a_row, draws, gone, seek, resume, dead_engine, no_engine, told_to_stop, wrong_key, day_limit, bot_limit, leaves_late, same_state, no_clock, several, seek_more, twice, power]


def main():
    words, at_once = sys.argv[1:], len(TESTS)
    if "-j" in words:
        i = words.index("-j")
        at_once, words = int(words[i + 1]), words[:i] + words[i + 2:]
    turn = threading.Semaphore(at_once)
    chosen = [t for t in TESTS if not words or t.__name__ in words]
    results, runs = {}, {}
    make = Run.__init__

    def remember(self, *a, **k):
        make(self, *a, **k)
        runs[threading.current_thread().name] = self
    Run.__init__ = remember

    def one(test):
        turn.acquire()
        begun = time.monotonic()
        try:
            seen, must = test()
        except Exception:
            seen, must = traceback.format_exc(limit=3), {"no error in the test": False}
        turn.release()
        r = runs.get(test.__name__)
        if r:
            r.site.closed = True
            must["kept Lichess's rules"] = not r.site.wrong
            must["no error in the bot"] = not any("Traceback" in x or "error:" in x for x in r.lines)
        results[test.__name__] = seen, must, time.monotonic() - begun
    threads = [threading.Thread(target=one, args=(t,), name=t.__name__) for t in chosen]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    failed = 0
    for t in chosen:
        seen, must, seconds = results[t.__name__]
        bad = [k for k, v in must.items() if not v]
        failed += bool(bad)
        print(f"{'FAILED' if bad else 'ok':7}{t.__name__:14}{seconds:4.0f} s  {seen}")
        if bad:
            r = runs.get(t.__name__)
            print("       not true:", "; ".join(bad))
            if r:
                print("       rules broken:", r.site.wrong[:6])
                print("       the bot said:", *("\n         " + x for x in r.lines[-25:]))
    print(f"\n{len(chosen) - failed} of {len(chosen)} fine")
    sys.stdout.flush()
    os._exit(bool(failed))


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    main()
