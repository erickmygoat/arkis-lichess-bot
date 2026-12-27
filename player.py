"""
One game on Lichess, from the first message of its stream to the result.

Everything that happens (a message from Lichess, a line from the engine, time passing) goes through one queue and is
handled by one thread, in order. So a resignation in the middle of thinking, a lost connection or an engine that has
stopped are ordinary messages, not special cases.
"""
from __future__ import annotations

import itertools
import queue
import subprocess
import threading
import time
from collections import deque
from datetime import datetime, timezone
from pathlib import Path

import chess
import chess.pgn

from lichess import Lichess, LichessError, Unreachable

BELOW_NORMAL, NO_WINDOW = 0x4000, 0x08000000
ENDED = {"mate": "checkmate", "resign": "resignation", "stalemate": "stalemate", "timeout": "the other side left", "draw": "draw",
         "outoftime": "time", "cheat": "cheating found by Lichess", "noStart": "no first move", "aborted": "aborted",
         "unknownFinish": "unknown", "insufficientMaterialClaim": "draw", "variantEnd": "variant rule"}
SHORTEST, LONGEST = 5, 90               # seconds a move in a game without a clock; how long exactly, it decides itself (see _sure)
DRAW_FROM, DRAW_SCORE = 40, 10          # it takes a draw from half move 40 on, if it isn't better than this (centipawns)


class Engine:
    """ARKIS, spoken to in UCI. Whatever it says goes to `said(engine, line)`; line None: it has stopped."""
    def __init__(self, path: Path, options: dict):
        self.path, self.said, self.options = path, None, {}
        self.process = subprocess.Popen([str(path)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                        encoding="utf-8", errors="replace", bufsize=1, cwd=str(path.parent),
                                        creationflags=BELOW_NORMAL | NO_WINDOW)
        self.has: set[str] = set()
        self._ready = threading.Semaphore(0)
        threading.Thread(target=self._listen, daemon=True).start()
        self.send("uci")
        self._wait(20)
        self.set(options)

    def _listen(self):
        for line in self.process.stdout:
            line = line.strip()
            if line.startswith("option name "):
                self.has.add(line[12:].split(" type ")[0])
            elif line in ("uciok", "readyok"):
                self._ready.release()
            elif self.said:
                self.said(self, line)
        if self.said:
            self.said(self, None)
        self._ready.release()

    def _wait(self, seconds: float):
        if not self._ready.acquire(timeout=seconds) or not self.alive:
            self.close()
            raise OSError("the engine does not answer")

    @property
    def alive(self) -> bool:
        return self.process.poll() is None

    def send(self, line: str):
        try:
            self.process.stdin.write(line + "\n")
            self.process.stdin.flush()
        except (OSError, ValueError):
            pass                                    # it has stopped: _listen reports that

    def set(self, options: dict, wait: bool = True):
        for name, value in options.items():
            if name in self.has and self.options.get(name) != value:
                self.options[name] = value
                self.send(f"setoption name {name} value {str(value).lower() if isinstance(value, bool) else value}")
        if wait:
            self.send("isready")
            self._wait(60)

    def new_game(self):
        self.send("ucinewgame")
        self.send("isready")
        self._wait(60)

    def close(self):
        self.said = None
        self.send("quit")
        try:
            self.process.wait(2)
        except subprocess.TimeoutExpired:
            self.process.kill()
        try:
            self.process.stdin.close()
        except (OSError, ValueError):
            pass                                    # words nobody reads any more


class Search:
    """One "go". The engine answers each with exactly one "bestmove", in the same order."""
    def __init__(self, ply: int, ponder: str | None, until: float):
        self.ply, self.ponder, self.until = ply, ponder, until      # until: when it must have answered (monotonic seconds)
        self.stopped = None
        self.begun = self.since = time.monotonic()                  # since: how long the move it likes best has been the same one
        self.choice: str | None = None
        self.free = False                                           # no clock: it moves when it is sure


class Game(threading.Thread):
    def __init__(self, api: Lichess, start: dict, me: str, engine, folder: Path, tell, log, share=lambda: None, ponders=lambda: True):
        """start: the "game" of Lichess's gameStart; engine(): gives an engine, engine(broken) a new one instead;
        share(): how many threads this game may use now, while others may be running;
        ponders(): whether it may think on the other side's time."""
        super().__init__(daemon=True, name="game " + (start.get("gameId") or start["id"]))
        self.api, self.me, self.get_engine, self.folder, self.tell, self.log, self.share = api, me.lower(), engine, folder, tell, log, share
        self.ponders = ponders
        self.id = start.get("gameId") or start["id"]
        self.seconds_left = start.get("secondsLeft")
        self.box: queue.Queue = queue.Queue()
        self.over = threading.Event()
        self.round = 0                              # counts the connections; messages of an older one don't count
        self.sign = time.monotonic()                # the stream's last sign of life
        self.full: dict | None = None
        self.board = chess.Board()
        self.moves: list[str] = []                  # as Lichess writes them (castling in a game from a position: king takes rook)
        self.side = chess.WHITE
        self.clock = {chess.WHITE: 0, chess.BLACK: 0}
        self.turn_began = time.monotonic()
        self.search: Search | None = None
        self.asked: deque[Search] = deque()
        self.engine: Engine | None = None
        self.deaths = 0
        self.expected: str | None = None
        self.sent: tuple[int, float] | None = None  # half move and time of the move it sent last
        self.score: chess.engine.PovScore | None = None
        self.depth, self.line, self.speed = 0, [], 0
        self.line_ply = 0                           # the position its line of moves begins in
        self.told = 0.0
        self.guesses = self.right = 0               # how often it expected the other side's move
        self.comments: dict[int, list[str]] = {}
        self.answered_draw = self.answered_takeback = -1
        self.claim_at: float | None = None
        self.end_at: float | None = None            # when it takes the result from the other stream, if its own stays silent
        self.result = "*"
        self.reason = "unterminated"
        self.finish: dict = {}

    # ---- from outside ------------------------------------------------------------------------------------------------
    def resign(self):
        self.box.put(("resign", None))

    def finished(self, game: dict):
        """Lichess's gameFinish: the change of the rating stands only there."""
        self.finish = game
        self.box.put(("finish", game))

    @property
    def opponent(self) -> dict:
        return (self.full or {}).get("black" if self.side == chess.WHITE else "white", {})

    # ---- the stream ----------------------------------------------------------------------------------------------------
    def _read(self, number: int):
        wait, missing = 0.5, 0
        while not self.over.is_set() and number == self.round:
            try:
                for message in self.api.stream(f"/api/bot/game/stream/{self.id}", self.over):
                    if number != self.round:
                        return
                    wait, missing = 0.5, 0
                    if message is not None:
                        self.box.put(("lichess", message, self.sign))
                    self.sign = time.monotonic()
            except LichessError as e:
                missing += e.status == 404
                if missing >= 3 or e.status in (401, 403):
                    return self.box.put(("lost", f"Lichess doesn't show this game any more: {e}"))
                wait = max(wait, self.api.quiet_for + 0.5)
            except Unreachable as e:
                self.log(f"{self.id}: {e}, trying again")
            except Exception as e:                  # never deaf in the middle of a game
                self.log(f"{self.id}: error: {type(e).__name__}: {e}, trying again")
            if self.over.wait(wait):
                return
            wait = min(wait * 2, 10)

    def _connect(self):
        self.round += 1
        threading.Thread(target=self._read, args=(self.round,), daemon=True).start()

    # ---- the loop --------------------------------------------------------------------------------------------------------
    def run(self):
        try:
            self.engine = self._engine()
            self.engine.new_game()
            self._connect()
            while not self.over.is_set():
                try:
                    kind, *what = self.box.get(timeout=0.05)
                except queue.Empty:
                    kind = None
                if kind == "lichess":
                    self._message(*what)
                elif kind == "engine":
                    self._engine_said(*what)
                elif kind == "resign":
                    self._quietly(lambda: self.api.resign(self.id) if len(self.board.move_stack) > 1 else self.api.abort(self.id))
                elif kind == "finish":
                    self._finish_from_events(what[0])
                elif kind == "lost":
                    self.log(f"{self.id}: {what[0]}")
                    self.over.set()
                self._time_passes()
        except Exception as e:                      # nothing may stop the bot: this game is lost, the next one is not
            self.log(f"{self.id}: error: {type(e).__name__}: {e}")
        finally:
            self.over.set()
            if self.engine:
                self.engine.send("stop")
                self.engine.said = None
            if self.full and self.reason == "unterminated":
                self._quietly(lambda: self.api.resign(self.id))         # nobody should have to wait for it
            try:
                self._save()
            except (OSError, ValueError) as e:
                self.log(f"{self.id}: could not save the game: {e}")
            self.tell("over", self)

    def _quietly(self, ask):
        """A question whose failure doesn't matter much: written to the log, not more."""
        try:
            ask()
            return True
        except (LichessError, Unreachable) as e:
            self.log(f"{self.id}: {e}")
            return False

    # ---- what Lichess says -------------------------------------------------------------------------------------------------
    def _message(self, message: dict, sign_before: float):
        kind = message.get("type")
        if kind == "gameFull":
            begins = self.full is None
            self.full = message
            self.side = chess.WHITE if (message.get("white") or {}).get("id", "").lower() == self.me else chess.BLACK
            if begins:
                self.log(f"{self.id}: {self.name(True)} - {self.name(False)}, {self.clock_name()}, {'rated' if message.get('rated') else 'friendly'}")
            self._state(message["state"], sign_before if not begins else None, begins)
        elif kind == "gameState":
            self._state(message, None, False)
        elif kind == "opponentGone":
            gone, seconds = message.get("gone"), message.get("claimWinInSeconds")
            self.claim_at = time.monotonic() + seconds + 0.5 if gone and seconds is not None else None

    def _state(self, state: dict, known_since: float | None, begins: bool):
        """known_since: after a gap in the stream, the moment up to which nothing had happened."""
        moves, now, old = state.get("moves", "").split(), time.monotonic(), self.moves
        if begins or moves[:len(old)] != old:       # the beginning, or a move was taken back
            first = self.full.get("initialFen", "startpos")
            self.board = chess.Board() if first == "startpos" else chess.Board(first)
            old = []
        for uci in moves[len(old):]:
            self.board.push(self.board.parse_uci(uci))
        self.moves = moves
        fresh = begins or len(moves) != len(old) or not old
        self.clock = {chess.WHITE: state.get("wtime") or 0, chess.BLACK: state.get("btime") or 0}
        if begins and self.seconds_left is not None and self.board.turn == self.side:
            self.clock[self.side] = min(self.clock[self.side], int(self.seconds_left * 1000))
        if fresh:
            self.turn_began = known_since or now
            if moves and not begins:                # the clock of the one who has just moved
                left = self.clock[not self.board.turn] / 1000
                self.comments.setdefault(len(moves), []).append(f"[%clk {int(left // 3600)}:{int(left // 60 % 60):02}:{left % 60:04.1f}]")
            self.claim_at = None
        if state.get("status", "started") not in ("started", "created"):
            return self._ended(state["status"], state.get("winner"))
        waiting = self.sent and self.sent[0] == len(moves) and self.board.turn == self.side      # its move is on the way
        if fresh or not self.search and not waiting:
            self._next()
        self._offers(state)
        self._show(True)

    def _offers(self, state: dict):
        ply, other = self.board.ply(), "b" if self.side == chess.WHITE else "w"
        if state.get(other + "draw") and self.answered_draw != ply:
            self.answered_draw = ply
            mine = self.score.pov(self.side).score(mate_score=10000) if self.score else 10000
            yes = ply >= DRAW_FROM and mine <= DRAW_SCORE
            self.log(f"{self.id}: draw offered, answered {'yes' if yes else 'no'} (own score {mine / 100:+.2f})")
            self._quietly(lambda: self.api.answer_draw(self.id, yes))
        if state.get(other + "takeback") and self.answered_takeback != ply:
            self.answered_takeback = ply
            self._quietly(lambda: self.api.refuse_takeback(self.id))

    def _ended(self, status: str, winner: str | None):
        self.reason = ENDED.get(status, status)
        self.result = {"white": "1-0", "black": "0-1"}.get(winner, "*" if status in ("aborted", "noStart") else "1/2-1/2")
        self.over.set()

    def _finish_from_events(self, game: dict):
        self.end_at = time.monotonic() + 2          # its own stream says it too, and brings the last move

    # ---- thinking ----------------------------------------------------------------------------------------------------------
    def _engine(self) -> Engine:
        engine = self.get_engine(self.engine)
        engine.said = lambda who, line: self.box.put(("engine", who, line))
        engine.set({"Move Overhead": min(1000, int(self.api.lag * 1000) + 60)})
        return engine

    def left(self) -> float:
        """Seconds on its own clock now."""
        running = self.board.turn == self.side and len(self.board.move_stack) > 1       # the clocks start after one move each
        return self.clock[self.side] / 1000 - (time.monotonic() - self.turn_began if running else 0)

    def _next(self):
        """After every change: think if it is ARKIS's turn, otherwise go on thinking on the other side's time."""
        ply, turn = len(self.board.move_stack), self.board.turn == self.side
        guess = self.search.ponder if self.search and self.search.ply == ply else None
        self.guesses += bool(turn and guess)
        if turn and guess and self.board.move_stack[-1].uci() == guess:
            self.right += 1
            self.search.ponder = None               # it guessed right and has been thinking about this all along
            self.search.until = time.monotonic() + max(0.05, self.left() - 0.25 - self.api.lag)
            return self.engine.send("ponderhit")
        self._stop()
        if self.board.is_game_over(claim_draw=False):
            return
        if turn:
            self._go(None)
        elif self.ponders() and self.expected and self.sent and self.sent[0] == ply - 1 and self.full.get("clock"):
            try:
                if self.board.is_legal(guess := self.board.parse_uci(self.expected)):
                    self._go(guess.uci())
            except ValueError:
                pass

    def _go(self, ponder: str | None):
        ply = len(self.board.move_stack)
        if not self.asked and (threads := self.share()):    # the engine rests: the moment to take more or less of the PC
            self.engine.set({"Threads": threads}, wait=False)
        moves = [m.uci() for m in self.board.move_stack] + ([ponder] if ponder else [])
        first = self.full.get("initialFen", "startpos")
        self.engine.send("position " + ("startpos" if first == "startpos" else "fen " + first) + (" moves " + " ".join(moves) if moves else ""))
        clock = self.full.get("clock") or {"initial": 60000, "increment": 0}
        left = self.left()
        if not ponder and (ply < 2 or not self.full.get("clock")):      # no clock runs yet, but Lichess ends a game that doesn't begin
            seconds = min(5.0, max(0.3, (clock["initial"] + 40 * clock["increment"]) / 40000)) if self.full.get("clock") else LONGEST
            self.engine.send(f"go movetime {int(seconds * 1000)}")
            until = time.monotonic() + seconds + 3
        else:
            mine, other = max(1, int(left * 1000)), max(1, self.clock[not self.side])
            white, black = (mine, other) if self.side == chess.WHITE else (other, mine)
            self.engine.send(f"go {'ponder ' if ponder else ''}wtime {white} btime {black} winc {clock['increment']} binc {clock['increment']}")
            until = float("inf") if ponder else time.monotonic() + max(0.05, left - 0.25 - self.api.lag)
        self.search = Search(ply + bool(ponder), ponder, until)
        self.search.free = not self.full.get("clock")
        self.asked.append(self.search)
        if not ponder:
            self.depth, self.line = 0, []

    def _stop(self):
        if self.search:
            self.engine.send("stop")                # its answer is still to come and belongs to nobody
            self.search = None

    def _engine_said(self, who: Engine, line: str | None):
        if who is not self.engine:
            return
        if line is None:
            return self._engine_died()
        if line.startswith("info ") and " pv " in line and self.asked and self.asked[0] is self.search:
            self._info(line.split())
        elif line.startswith("bestmove") and self.asked:
            search = self.asked.popleft()
            if search is not self.search:
                return
            self.search = None
            if search.ponder:                       # it had enough early: an ordinary search follows the other side's move
                return
            words = line.split()
            try:
                move = self.board.parse_uci(words[1])
            except (ValueError, IndexError):
                self.log(f"{self.id}: the engine answered {line!r} in {self.board.fen()}")
                return self._engine_died()
            self.expected = words[3] if len(words) > 3 and words[2] == "ponder" else self.line[1] if len(self.line) > 1 and self.line[0] == words[1] else None
            self._play(move)

    def _info(self, words: list[str]):
        value = lambda name: words[words.index(name) + 1] if name in words else None
        if "lowerbound" in words or "upperbound" in words or value("multipv") not in (None, "1") or "score" not in words:
            return
        kind, number = words[words.index("score") + 1:words.index("score") + 3]
        score = chess.engine.Mate(int(number)) if kind == "mate" else chess.engine.Cp(int(number))
        self.score = chess.engine.PovScore(score, self.side)
        self.depth, self.speed, self.line = int(value("depth") or 0), int(value("nps") or 0), words[words.index("pv") + 1:]
        self.line_ply = self.search.ply
        if self.line and self.line[0] != self.search.choice:
            self.search.choice, self.search.since = self.line[0], time.monotonic()
        self._show()

    def _play(self, move: chess.Move):
        ply = len(self.board.move_stack)
        self.sent = (ply, time.monotonic())
        if self.score:
            white = self.score.white()
            self.comments.setdefault(ply + 1, []).insert(0, f"[%eval {'#%d' % white.mate() if white.is_mate() else '%.2f' % (white.score() / 100)}]")
        for wait in itertools.chain((0.2, 0.4, 0.8), itertools.repeat(1.5)):
            try:
                self.api.move(self.id, move.uci())
                self.sent = (ply, time.monotonic())
                return
            except LichessError as e:
                self.log(f"{self.id}: move {move.uci()}: {e}")
                if e.status == 429:
                    wait = self.api.quiet_for + 0.1
                elif e.status < 500:
                    break                           # not our turn, or over
            except Unreachable as e:
                self.log(f"{self.id}: move {move.uci()}: {e}")
            if self.left() < -5 or self.over.wait(wait):
                break
        self.sent = None
        self._connect()                             # ask how the game stands

    def _engine_died(self):
        """Start ARKIS again and go on. If it keeps dying: play what it liked last, or any move that is allowed."""
        self.deaths += 1
        self.log(f"{self.id}: the engine stopped working, starting it again ({self.deaths})")
        self.asked.clear()
        self.search = None
        liked = self.line[0] if self.line else None
        self.engine = self._engine()
        if self.board.turn != self.side or self.over.is_set():
            return
        if self.deaths > 3 or self.left() < 2:
            allowed = {m.uci(): m for m in self.board.legal_moves}
            if allowed:
                self.expected = None
                self._play(allowed.get(liked) or next((m for m in allowed.values() if self.board.is_capture(m)), next(iter(allowed.values()))))
        else:
            self._go(None)

    def _sure(self, now: float) -> bool:
        """Without a clock it thinks for as long as the move needs: until its choice has stood for three quarters of the time.
        A clear move takes seconds; one it keeps changing its mind about takes up to LONGEST."""
        s = self.search
        thought, mate = now - s.begun, self.score is not None and s.choice and self.score.is_mate()
        if self.board.legal_moves.count() == 1:
            return thought > 0.5
        return bool(s.choice) and thought >= (SHORTEST / 3 if mate else SHORTEST) and now - s.since >= 0.75 * thought

    # ---- time passes ---------------------------------------------------------------------------------------------------------
    def _time_passes(self):
        now, ply = time.monotonic(), len(self.board.move_stack)
        if self.end_at and now > self.end_at and not self.over.is_set():
            return self._ended((self.finish.get("status") or {}).get("name", "unknownFinish"), self.finish.get("winner"))
        if self.over.is_set() or not self.full:
            return
        s = self.search
        if s and s.free and s.stopped is None and self._sure(now):
            self.engine.send("stop")
            s.stopped = now
        if s and not s.ponder and now > s.until:
            if s.stopped is None:
                self.engine.send("stop")
                s.stopped = now
            elif now > s.stopped + 1.5:             # it doesn't even answer that
                self.engine.process.kill()
                s.until = float("inf")
        if self.sent and self.sent[0] == ply and now > self.sent[1] + 5 and self.board.turn == self.side and not s:
            self.sent = None                        # the move was sent, but Lichess never showed it: ask how the game stands
            self._connect()
        if self.claim_at and now > self.claim_at:
            self.claim_at = None if self._quietly(lambda: self.api.claim_victory(self.id)) else now + 5
        if ply < 2 and self.board.turn != self.side and now > self.turn_began + 60:
            self.turn_began = now
            self._quietly(lambda: self.api.abort(self.id))
        self._show()

    # ---- for the window, and for later -------------------------------------------------------------------------------------------
    def name(self, white: bool, full: bool = True) -> str:
        p = (self.full or {}).get("white" if white else "black") or {}
        name = p.get("name") or (f"Stockfish level {p['aiLevel']}" if "aiLevel" in p else "Anonymous")
        return (f"{p['title']} " if full and p.get("title") else "") + name + (f" ({p['rating']}{'?' if p.get('provisional') else ''})" if full and p.get("rating") else "")

    def clock_name(self) -> str:
        c = (self.full or {}).get("clock")
        return f"{c['initial'] / 60000:g}+{c['increment'] // 1000}" if c else "no clock"

    def view(self) -> dict:
        """The game in plain values, for the window (which runs in another thread)."""
        board, line, ponder = self.board.copy(stack=False), [], self.search.ponder if self.search else None
        ply = len(self.board.move_stack)
        if ponder and self.line_ply == ply + 1:
            line, _ = ["(" + board.san(board.parse_uci(ponder)) + ")"], board.push_uci(ponder)
        if self.line_ply == ply + bool(line):
            for uci in self.line[:6]:
                try:
                    move = board.parse_uci(uci)
                except ValueError:
                    break
                line.append(board.san(move))
                board.push(move)
        score = self.score.white() if self.score else None              # as on Lichess: + White is better, - Black is
        mine = self.score.pov(self.side).score(mate_score=10000) / 83 if self.score else 0      # x 1.2: Stockfish's scale
        return {"id": self.id, "fen": self.board.fen(), "last": self.board.peek().uci() if self.board.move_stack else None, "white_below": self.side,
                "names": {c: self.name(c) for c in (True, False)}, "clock": dict(self.clock), "at": self.turn_began, "over": self.over.is_set(),
                "runs": self.board.turn if ply > 1 and not self.over.is_set() else None, "clock_name": self.clock_name(), "rated": bool((self.full or {}).get("rated")),
                "score": None if not score else f"mate in {abs(score.mate())}" if score.is_mate() else f"{score.score() / 83:+.1f}", "mine": mine,
                "depth": self.depth, "speed": self.speed, "line": " ".join(line), "result": self.result, "reason": self.reason}

    def _show(self, now: bool = False):
        if now or time.monotonic() > self.told + 0.25:
            self.told = time.monotonic()
            self.tell("game", self.view())

    def _save(self):
        if not self.full or not self.board.move_stack:
            return
        first = self.full.get("initialFen", "startpos")
        g = chess.pgn.Game.from_board(self.board)
        begun = datetime.fromtimestamp(self.full.get("createdAt", time.time() * 1000) / 1000, timezone.utc)
        speed = str(self.full.get("speed") or (self.full.get("perf") or {}).get("name", "")).lower()
        g.headers.clear()
        g.headers.update({"Event": f"{'Rated' if self.full.get('rated') else 'Casual'} {speed} game", "Site": f"https://lichess.org/{self.id}",
                          "Date": begun.strftime("%Y.%m.%d"), "Round": "-", "White": self.name(True, False), "Black": self.name(False, False), "Result": self.result,
                          "UTCDate": begun.strftime("%Y.%m.%d"), "UTCTime": begun.strftime("%H:%M:%S")})
        for colour in ("white", "black"):
            if (self.full.get(colour) or {}).get("rating"):
                g.headers[colour.title() + "Elo"] = str(self.full[colour]["rating"])
            if (self.full.get(colour) or {}).get("title"):
                g.headers[colour.title() + "Title"] = self.full[colour]["title"]
        c = self.full.get("clock")
        g.headers["TimeControl"] = f"{c['initial'] // 1000}+{c['increment'] // 1000}" if c else "-"
        g.headers["Termination"] = self.reason
        if first != "startpos":
            g.headers["SetUp"], g.headers["FEN"] = "1", first
        for ply, node in enumerate(g.mainline(), 1):
            node.comment = " ".join(self.comments.get(ply, []))
        self.folder.mkdir(parents=True, exist_ok=True)
        clean = lambda s: "".join(x if x.isalnum() or x in "-_" else "-" for x in s)
        self.file = self.folder / f"{datetime.now():%Y-%m-%d_%H%M}_{clean(self.name(True, False))}_vs_{clean(self.name(False, False))}_{clean(self.id)}.pgn"
        self.file.write_text(str(g) + "\n", encoding="utf-8")
