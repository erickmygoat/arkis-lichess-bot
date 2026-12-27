"""
ARKIS on Lichess: the window. Open it with a double click ("ARKIS on Lichess" in the project folder).

First it leads through the account: get the key, paste it, make the account a bot. From then on, opening the window puts
ARKIS online and closing it takes ARKIS offline again; it shows the running games and has the switches for challenging
other bots, for how many games at once and for rated games. Everything that needs the internet runs beside it, so the
window never hangs.
"""
from __future__ import annotations

import argparse
import ctypes
import os
import queue
import sys
import threading
import time
import tkinter as tk
import webbrowser
from collections import deque
from pathlib import Path
from tkinter import filedialog, messagebox

import chess

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import bot                                                                                  # noqa: E402
import lichess                                                                              # noqa: E402

BACK, CARD, LINE, TEXT, DIM, ACCENT, GOOD, BAD = "#14181D", "#1C2229", "#28303A", "#E8ECEF", "#9AA7B2", "#2FB99A", "#3FCBAB", "#E8736D"
FONT = "Segoe UI"
WIDE = 470
CLOCKS, AT_ONCE = ("1+1", "3+2", "5+3", "10+5"), (1, 2, 4, 8)
EMPTY = "8/8/8/8/8/8/8/8 w - - 0 1"


def verdict(g: dict) -> tuple[str, str]:
    """How a game (player.Game.view) stands for ARKIS: words and their colour. The number is Lichess's: + White is better, - Black is."""
    if g["over"]:
        mine = {"1-0": 1, "0-1": -1, "1/2-1/2": 0}.get(g["result"])
        mine = mine if mine is None or g["white_below"] else -mine
        return {None: ("Not played", DIM), 1: ("ARKIS won", GOOD), 0: ("A draw", TEXT), -1: ("ARKIS lost", BAD)}[mine]
    if not g["score"]:
        return "Thinking...", DIM
    m = g["mine"]
    how = "About equal" if abs(m) < 0.4 else "ARKIS is " + (("a bit better" if m < 1 else "better" if m < 3 else "winning") if m > 0 else
                                                            ("a bit worse" if m > -1 else "worse" if m > -3 else "losing"))
    return f"{how}   {g['score']}", TEXT if abs(m) < 1 else GOOD if m > 0 else BAD


def time_left(g: dict, white: bool) -> str:
    if g["clock_name"] == "no clock":
        return ""
    left = max(0.0, g["clock"][white] / 1000 - (time.monotonic() - g["at"] if g["runs"] is white else 0))
    return f"{int(left // 60)}:{int(left % 60):02}" + (f".{int(left * 10 % 10)}" if left < 20 else "")


def put(label: tk.Label, words: str, color: str):
    if (label["text"], str(label["fg"])) != (words, color):
        label.config(text=words, fg=color)


class Button(tk.Label):
    """A flat button. main=True: the one to press next."""
    def __init__(self, parent, text, press, main=False, small=False):
        super().__init__(parent, text=text, cursor="hand2", padx=12 if small else 18, pady=4 if small else 9,
                         font=(FONT, 9 if small else 11, "normal" if small else "bold"))
        self.press, self.main, self.on = press, main, True
        self.bind("<Button-1>", lambda e: self.on and self.press())
        self.bind("<Enter>", lambda e: self.paint(True))
        self.bind("<Leave>", lambda e: self.paint(False))
        self.paint(False)

    def paint(self, over):
        if not self.on:
            self.config(bg=LINE, fg=DIM, cursor="arrow")
        elif self.main:
            self.config(bg="#3FCBAB" if over else ACCENT, fg="#07211B", cursor="hand2")
        else:
            self.config(bg="#34404C" if over else LINE, fg=TEXT, cursor="hand2")

    def set(self, on=True, text=None, main=None):
        self.on = on
        if main is not None:
            self.main = main
        if text is not None:
            self.config(text=text)
        self.paint(False)


class Switch(tk.Canvas):
    """On or off."""
    def __init__(self, parent, on, changed):
        super().__init__(parent, width=40, height=22, bg=parent["bg"], highlightthickness=0, cursor="hand2")
        self.on, self.changed = on, changed
        self.bind("<Button-1>", lambda e: self.flip())
        self.paint()

    def flip(self):
        self.on = not self.on
        self.paint()
        self.changed(self.on)

    def paint(self):
        self.delete("all")
        back, knob = ACCENT if self.on else "#3A4550", 20 if self.on else 2
        self.create_oval(1, 1, 20, 20, fill=back, width=0)
        self.create_oval(20, 1, 39, 20, fill=back, width=0)
        self.create_rectangle(10, 1, 30, 21, fill=back, width=0)
        self.create_oval(knob, 3, knob + 16, 19, fill="#F4F6F8", width=0)


class Board(tk.Canvas):
    """The position with the last move marked, in the app's colours."""
    SHAPES = dict(zip("kqrbnp", "\u265A\u265B\u265C\u265D\u265E\u265F"))

    def __init__(self, parent, field):
        super().__init__(parent, width=8 * field, height=8 * field, bg=BACK, highlightthickness=0)
        self.field, self.shown = field, None
        self.show(chess.STARTING_FEN)

    def show(self, fen, last=None, white_below=True):
        if self.shown == (fen, last, white_below):
            return
        self.shown = fen, last, white_below
        self.delete("all")
        f, position, font = self.field, chess.Board(fen), ("Segoe UI Symbol", -round(self.field * 0.74))
        for square in chess.SQUARES:
            column, row = chess.square_file(square), chess.square_rank(square)
            light, marked = (column + row) % 2, last and chess.square_name(square) in (last[:2], last[2:4])
            x, y = (column, 7 - row) if white_below else (7 - column, row)
            self.create_rectangle(x * f, y * f, x * f + f, y * f + f, width=0,
                                  fill=("#E9D88A" if light else "#B9A84F") if marked else "#E4E3D3" if light else "#6E917F")
            piece = position.piece_at(square)
            if piece:
                shape, middle = self.SHAPES[piece.symbol().lower()], (x * f + f / 2, y * f + f / 2)
                for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)) if piece.color else ():
                    self.create_text(middle[0] + dx, middle[1] + dy, text=shape, font=font, fill="#2A3138")
                self.create_text(*middle, text=shape, font=font, fill="#FBFBF8" if piece.color else "#22282E")


class Small(tk.Frame):
    """One of several games: the other side above, ARKIS below and how it stands. A click shows it on the big board."""
    def __init__(self, parent, field, row, choose):
        super().__init__(parent, bg=BACK, padx=5, pady=2, highlightthickness=2, highlightbackground=BACK)
        self.name, self.other_clock = self.line(8 * field, row)
        self.board = Board(self, field)
        self.board.pack()
        self.words, self.own_clock = self.line(8 * field, row)
        for part in (self, self.board, self.name, self.other_clock, self.words, self.own_clock):
            part.bind("<Button-1>", lambda e: choose())

    def line(self, width, height):
        row = tk.Frame(self, bg=BACK, width=width, height=height)
        row.pack()
        row.pack_propagate(False)
        clock, words = tk.Label(row, bg=BACK, fg=TEXT, font=("Consolas", 10, "bold")), tk.Label(row, bg=BACK, fg=TEXT, font=(FONT, 9), anchor="w")
        clock.pack(side="right")
        words.pack(side="left")
        return words, clock

    def show(self, g, chosen):
        self.config(highlightbackground=ACCENT if chosen else BACK, cursor="hand2" if g else "arrow")
        if not g:
            self.board.show(EMPTY)
            put(self.name, "free", DIM)
            return
        self.board.show(g["fen"], g["last"], g["white_below"])
        put(self.name, g["names"][not g["white_below"]].removeprefix("BOT "), TEXT)
        words, color = verdict(g)
        put(self.words, words.removeprefix("ARKIS is ").removeprefix("ARKIS "), color)

    def tick(self, g):
        for label, white in ((self.other_clock, not g["white_below"]), (self.own_clock, g["white_below"])):
            put(label, time_left(g, white), ACCENT if g["runs"] is white else TEXT)


class Window:
    def __init__(self, root: tk.Tk, site: str = lichess.SITE, folder: Path | None = None):
        self.root, self.site = root, site
        self.data, self.games = folder or lichess.DATA, folder / "games" if folder else bot.GAMES
        self.settings = bot.Settings.load(self.data / "settings.json")
        self.zoom = root.winfo_fpixels("1i") / 96       # Windows's scaling of the screen
        self.bot: bot.Bot | None = None
        self.game: dict | None = None                   # player.Game.view() of the game on the big board
        self.places: list[dict | None] = []             # the games on the small boards
        self.small: list[Small] = []
        self.ended: dict[str, float] = {}               # when a game was over
        self.playing = self.closing = False             # playing: the page with the board is up
        self.todo: queue.Queue = queue.Queue()          # what the threads beside the window want done in it
        self.api: lichess.Lichess | None = None
        self.me: dict = {}
        root.title("ARKIS on Lichess")
        root.configure(bg=BACK)
        root.resizable(False, False)
        self.page = tk.Frame(root, bg=BACK)
        self.page.pack(fill="both", expand=True)
        root.bind("<Control-v>", lambda e: self.paste_key() if not self.playing else None)
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.dark_title()
        self.poll()
        try:
            key = os.environ.get("LICHESS_BOT_KEY") or lichess.load_key()
        except OSError:                                 # another Windows user, or a damaged file: ask for it again
            key = None
        self.setup()
        if key:
            self.check(key, new=False)

    # ---- small tools -------------------------------------------------------------------------------------------------
    def px(self, size: float) -> int:
        return round(size * self.zoom)

    def dark_title(self):
        self.root.update_idletasks()
        handle = ctypes.windll.user32.GetParent(self.root.winfo_id())
        ctypes.windll.dwmapi.DwmSetWindowAttribute(handle, 20, ctypes.byref(ctypes.c_int(1)), 4)

    def poll(self):
        while True:
            try:
                self.todo.get_nowait()()
            except queue.Empty:
                break
        if self.playing:
            self.clocks()
        self.root.after(60, self.poll)

    def beside(self, work, then):
        """Do `work` in a thread, then call then(result, error) in the window."""
        def run():
            try:
                result, error = work(), None
            except (lichess.LichessError, lichess.Unreachable, OSError) as e:
                result, error = None, e
            self.todo.put(lambda: then(result, error))
        threading.Thread(target=run, daemon=True).start()

    def text(self, parent, words, size=10, color=TEXT, bold=False, wrap=WIDE - 60, **pack):
        label = tk.Label(parent, text=words, bg=parent["bg"], fg=color, font=(FONT, size, "bold" if bold else "normal"), justify="left", wraplength=self.px(wrap), anchor="w")
        label.pack(**{"anchor": "w", "fill": "x", **pack})
        return label

    def clear(self):
        for child in self.page.winfo_children():
            child.destroy()

    # ---- the way to a bot account ------------------------------------------------------------------------------------
    def setup(self):
        self.playing = False
        self.clear()
        box = tk.Frame(self.page, bg=BACK, padx=26, pady=20)
        box.pack(fill="both")
        self.text(box, "ARKIS on Lichess", 17, bold=True)
        self.text(box, "Three steps, only once. Sign in on Lichess with ARKIS's own new account first, not with yours.", color=DIM, pady=(2, 12))

        def step(number, title, words, button, press, main):
            card = tk.Frame(box, bg=CARD, padx=16, pady=12)
            card.pack(fill="x", pady=5)
            self.text(card, f"{number}   {title}", 12, bold=True)
            label = self.text(card, words, color=DIM, pady=(3, 9))
            b = Button(card, button, press, main)
            b.pack(anchor="w")
            return label, b
        self.key_words, self.key_button = step(1, "Get the key", "Lichess opens with the only box it needs already ticked: \"Play games using the Bot API\". Press Create, then copy the key.",
                                               "Get the key", self.get_key, True)
        self.paste_words, self.paste_button = step(2, "Paste the key", "It stays on this PC, encrypted. Nobody else sees it: don't type it into a chat or say it aloud.",
                                                   "Paste the key", self.paste_key, False)
        self.bot_words, self.bot_button = step(3, "Make the account a bot", "Lichess only does this with an account that has never played. It can't be undone.",
                                               "Make it a bot", self.make_bot, False)
        self.bot_button.set(False)
        self.said = self.text(box, "", 10, pady=(12, 0))

    def say(self, words, color=TEXT):
        self.said.config(text=words, fg=color)

    def get_key(self):
        webbrowser.open(lichess.NEW_KEY)
        self.key_button.set(main=False)
        self.paste_button.set(main=True)
        self.say("Lichess is open in your browser. Look at the top right there: the name must be ARKIS's, not yours.")

    def paste_key(self):
        try:
            key = self.root.clipboard_get().strip()
        except tk.TclError:
            key = ""
        if not lichess.looks_like_a_key(key):
            return self.say("What you copied last isn't a key. On Lichess, press the copy button next to the key, then try again.", BAD)
        self.check(key, new=True)

    def check(self, key: str, new: bool):
        self.paste_button.set(False)
        self.say("Asking Lichess..." if new else "Signing in...", DIM)
        api = lichess.Lichess(key, self.site)

        def answered(me, error):
            self.paste_button.set(True)
            if error:
                if isinstance(error, lichess.LichessError) and error.status == 401:
                    return self.say("Lichess doesn't know this key. Get a new one with step 1.", BAD)
                return self.say(f"That didn't work: {error}. Check the internet and try again.", BAD)
            self.api, self.me = api, me
            if new:
                lichess.save_key(key)
                self.root.clipboard_clear()             # it is kept now; no need for it to stay in the clipboard
            self.signed_in()
        self.beside(api.account, answered)

    def signed_in(self):
        name, played = self.me.get("username", "?"), self.me.get("count", {}).get("all", 0)
        if self.me.get("title") == "BOT":
            return self.play()
        self.key_button.set(main=False)
        self.paste_button.set(main=False, text="Paste another key")
        self.paste_words.config(text=f"Done: the key belongs to @{name}.", fg=GOOD)
        if played:
            self.bot_button.set(False)
            return self.say(f"@{name} has already played {played} games, so Lichess won't make it a bot. Sign in on Lichess with ARKIS's new account and get a key there.", BAD)
        self.bot_button.set(True, f"Make @{name} a bot", main=True)
        self.say("One step left.", GOOD)

    def make_bot(self):
        name = self.me.get("username", "?")
        if not messagebox.askyesno("ARKIS on Lichess", f"Make @{name} a bot?\n\nThis can't be undone. The account can then only play as a bot.", parent=self.root):
            return
        self.bot_button.set(False)
        self.say("Asking Lichess...", DIM)

        def work():
            self.api.become_a_bot()
            return self.api.account()

        def answered(me, error):
            if error:
                self.bot_button.set(True)
                return self.say(f"Lichess said: {error}", BAD)
            self.me = me
            self.signed_in()
        self.beside(work, answered)

    # ---- ARKIS online --------------------------------------------------------------------------------------------------
    def play(self):
        self.clear()
        self.playing, self.game, self.news = True, None, deque(maxlen=20)
        box = tk.Frame(self.page, bg=BACK, padx=24, pady=20)
        box.pack(fill="both", expand=True)
        left, right = tk.Frame(box, bg=BACK), tk.Frame(box, bg=BACK)
        left.pack(side="left", fill="y")
        right.pack(side="left", fill="y", padx=(26, 0))

        self.text(left, "@" + self.me["username"], 17, bold=True)
        self.status = self.text(left, "Offline.", 10, DIM, wrap=310, pady=(1, 0))
        self.record = self.text(left, "", 9, DIM, wrap=310, pady=(1, 12))
        self.switch = Button(left, "Go online", self.go_online, True)
        self.switch.pack(anchor="w")
        card = tk.Frame(left, bg=CARD, padx=14, pady=8)
        card.pack(fill="x", pady=(14, 0))
        self.buttons = {}

        def choice(name, values):
            row = tk.Frame(card, bg=CARD)
            row.pack(fill="x", pady=(0, 8))
            for value in values:
                self.buttons[name, value] = b = Button(row, str(value), lambda v=value: self.change(name, v), main=value == getattr(self.settings, name), small=True)
                b.pack(side="left", padx=(0, 6))
        self.option(card, "Challenge other bots", "ARKIS asks other bots for games, with this clock.", "seek")
        choice("clock", CLOCKS)
        self.option(card, "Rated games", "They count for its rating.", "rated")
        self.text(card, "Games at once", 10, bold=True, pady=(6, 0))
        self.text(card, "They share the PC: fewer games, stronger moves.", 9, DIM, pady=(0, 6))
        choice("games", AT_ONCE)
        self.text(card, "Power", 10, bold=True, pady=(6, 0))
        self.text(card, "Quiet takes little of the PC and is used on battery; full takes all it can spare.", 9, DIM, wrap=292, pady=(0, 6))
        choice("power", tuple(bot.POWER))
        news = tk.Frame(left, bg=BACK, width=self.px(320), height=self.px(172))
        news.pack(fill="both", expand=True, pady=(12, 8))
        news.pack_propagate(False)
        self.news_label = self.text(news, "", 9, DIM, wrap=316, side="bottom")
        self.news_label.config(anchor="sw")             # the newest lines stay in view
        row = tk.Frame(left, bg=BACK)
        row.pack(fill="x", side="bottom")
        for words, press in (("Its page", lambda: webbrowser.open(f"{self.site}/@/{self.me['username']}")), ("Its games", self.open_games), ("Forget the key", self.forget)):
            Button(row, words, press, small=True).pack(side="left", padx=(0, 6))

        self.names, self.times = {}, {}
        for above in (True, False):
            row = tk.Frame(right, bg=BACK)
            row.pack(fill="x", pady=(0, 6) if above else (6, 0))
            self.times[above] = tk.Label(row, bg=BACK, fg=TEXT, font=("Consolas", 14, "bold"))
            self.times[above].pack(side="right")
            self.names[above] = self.text(row, " ", 11, bold=True, side="left")
            if above:
                self.board = Board(right, self.px(47))
                self.board.pack()
        self.verdict = self.text(right, "", 11, bold=True, wrap=370, pady=(8, 0))         # the number as on Lichess: + White, - Black
        self.thoughts = self.text(right, "", 10, DIM, wrap=370, pady=(0, 8))
        row = tk.Frame(right, bg=BACK)
        row.pack(fill="x")
        self.watch = Button(row, "Watch on Lichess", lambda: webbrowser.open(f"{self.site}/{self.game['id']}"), small=True)
        self.watch.pack(side="left", padx=(0, 6))
        self.quit = Button(row, "Give up this game", self.give_up, small=True)
        self.quit.pack(side="left")
        self.watch.set(False)
        self.quit.set(False)
        self.side, self.places = tk.Frame(box, bg=BACK), []
        self.arrange()
        self.show_record()
        self.go_online()

    def arrange(self):
        """The small boards: a place for every game at once. One game needs none."""
        n = max(self.settings.games, sum(bool(g) and not g["over"] for g in self.places))
        while len(self.places) > n:                     # free places go first, then games that are over
            self.places.pop(next(i for goes in (lambda g: not g, lambda g: g["over"]) for i, g in reversed(list(enumerate(self.places))) if goes(g)))
        self.places += [None] * (n - len(self.places))
        for child in self.side.winfo_children():
            child.destroy()
        self.side.pack_forget()
        self.small = []
        if n > 1:
            columns, field = (1, 30) if n == 2 else (2, 26) if n <= 4 else (3, 19) if n <= 9 else (5, 16)
            for i, g in enumerate(self.places):
                small = Small(self.side, self.px(field), self.px(20), lambda i=i: self.places[i] and self.show_game(self.places[i]))
                small.grid(row=i // columns, column=i % columns)
                small.show(g, bool(g and self.game and g["id"] == self.game["id"]))
                self.small.append(small)
            self.side.pack(side="left", fill="y", padx=(20, 0))

    def option(self, parent, title, words, name):
        row = tk.Frame(parent, bg=CARD)
        row.pack(fill="x", pady=6)
        Switch(row, getattr(self.settings, name), lambda on: self.change(name, on)).pack(side="right", anchor="n", pady=2)
        texts = tk.Frame(row, bg=CARD)
        texts.pack(side="left", fill="x", expand=True)
        self.text(texts, title, 10, bold=True)
        self.text(texts, words, 9, DIM, wrap=230)

    def change(self, name, value):
        setattr(self.settings, name, value)
        self.settings.save(self.data / "settings.json")
        for (kind, choice), button in self.buttons.items():
            button.set(main=choice == getattr(self.settings, kind))
        if name == "games":
            self.arrange()
        elif self.bot and name in ("clock", "rated"):
            self.bot.ask_again()

    def go_online(self):
        engine = Path(self.settings.engine) if self.settings.engine else bot.ENGINE
        if not engine.exists():
            self.status.config(text="There is no engine yet. Choose one: any chess engine that speaks UCI.", fg=BAD)
            self.switch.press = self.choose_engine
            return self.switch.set(True, "Choose the engine", main=True)
        self.status.config(text="Going online...", fg=DIM)
        self.bot = bot.Bot(self.api, self.me, self.settings, lambda kind, what: self.todo.put(lambda: self.heard(kind, what)), self.data, self.games)
        self.bot.start()
        self.switch.press = self.go_offline
        self.switch.set(True, "Go offline", main=False)

    @property
    def running(self) -> int:
        return sum(bool(g) and not g["over"] for g in self.places)

    def go_offline(self):
        self.bot.go_offline()
        self.switch.set(False, f"Goes offline after {'this game' if self.running == 1 else 'these games'}" if self.running else "Going offline...")

    def choose_engine(self):
        file = filedialog.askopenfilename(parent=self.root, title="Choose a chess engine (UCI)", filetypes=[("Programs", "*.exe"), ("All files", "*.*")])
        if file:
            self.change("engine", file)
            self.go_online()

    def give_up(self):
        game = self.game
        if messagebox.askyesno("ARKIS on Lichess", f"Give up the game {game['names'][True]} - {game['names'][False]}? ARKIS loses it.", parent=self.root) and self.bot:
            self.bot.give_up(game["id"])

    def open_games(self):
        self.games.mkdir(parents=True, exist_ok=True)
        os.startfile(self.games)

    def forget(self):
        if self.bot:
            return self.status.config(text="Go offline first, then the key can be forgotten.", fg=BAD)
        if messagebox.askyesno("ARKIS on Lichess", "Forget the key? ARKIS can only go online again with a new one.", parent=self.root):
            lichess.forget_key()
            self.setup()

    def close(self):
        if self.bot and not self.closing:
            n = self.running
            say, it = ("A game is", "it") if n == 1 else (f"{n} games are", "them")
            answer = n > 0 and messagebox.askyesnocancel("ARKIS on Lichess", f"{say} running.\n\nYes: ARKIS plays {it} to the end, then the window closes.\nNo: ARKIS gives {it} up, and the window closes now.", parent=self.root)
            if answer is None:
                return
            self.closing = True
            self.bot.go_offline(at_once=n > 0 and not answer)
            self.switch.set(False, f"Closes after {'this game' if n == 1 else 'these games'}" if answer else "Closing...")
            if not answer:
                self.root.after(12000, self.root.destroy)       # even if Lichess doesn't answer
        else:
            self.root.destroy()

    # ---- what the bot says ---------------------------------------------------------------------------------------------------
    def heard(self, kind, what):
        if kind == "state":
            self.status.config(text=what, fg=BAD if what.startswith(("No ", "It is already")) else GOOD)
        elif kind == "log":
            self.news.append(f"{time.strftime('%H:%M')}  {what}")
            self.news_label.config(text="\n".join(self.news))
        elif kind in ("game", "over"):
            self.seen(what if kind == "game" else what.view())
        elif kind == "me":
            self.me = what
            self.show_record()
        elif kind == "offline":
            self.bot = None
            if self.closing:
                return self.root.destroy()
            if self.status["text"].startswith(("Online", "Playing", "Going", "It has", "A game")):
                self.status.config(text="Offline.", fg=DIM)
            self.switch.press = self.go_online
            self.switch.set(True, "Go online", main=True)
        elif kind == "refused":
            self.status.config(text="Lichess doesn't take the key any more. Press \"Forget the key\" and get a new one.", fg=BAD)

    def show_record(self):
        kinds = {k: p for k in ("bullet", "blitz", "rapid", "classical") if (p := (self.me.get("perfs") or {}).get(k)) and p.get("games")}
        words = ["Rating: " + ", ".join(f"{k} {p['rating']}{'?' if p.get('prov') else ''}" for k, p in kinds.items())] if kinds else []
        if self.bot and (b := self.bot).won + b.drawn + b.lost:
            words.append(f"Since it went online: {b.won} won, {b.drawn} drawn, {b.lost} lost")
        self.record.config(text="\n".join(words))

    def seen(self, g):
        """News of a game: it keeps its place, a new one takes a free place or that of the game that ended first."""
        find = lambda: next((i for i, x in enumerate(self.places) if x and x["id"] == g["id"]), None)
        place, new = find(), False
        if place is None:
            if g["over"]:
                return                                  # late news of a game whose place is taken
            new, now = True, time.monotonic()
            free = [i for i, x in enumerate(self.places) if not x] or sorted((i for i, x in enumerate(self.places) if x["over"]), key=lambda i: self.ended.get(self.places[i]["id"], now))
            if free:
                place = free[0]
            else:                                       # more games than wanted: they were running already
                self.places.append(g)
                self.arrange()
                place = find()
        self.places[place] = g
        if g["over"]:
            self.ended.setdefault(g["id"], time.monotonic())
        big = self.game
        if not big or big["id"] == g["id"] or big["over"] and (new or time.monotonic() > self.ended.get(big["id"], 0) + 6):
            self.show_game(g)
        if self.small:
            self.small[place].show(g, g["id"] == self.game["id"])

    def show_game(self, g):
        if self.small and (not self.game or self.game["id"] != g["id"]):
            for small, x in zip(self.small, self.places):
                small.config(highlightbackground=ACCENT if x and x["id"] == g["id"] else BACK)
        self.game = g
        self.board.show(g["fen"], g["last"], g["white_below"])
        for above in (True, False):
            self.names[above].config(text=g["names"][g["white_below"] != above])
        words, color = verdict(g)
        put(self.verdict, f"{words} ({g['reason']})" if g["over"] else words, color)
        put(self.thoughts, f"depth {g['depth']}   {g['line']}" if g["score"] and not g["over"] else "", DIM)
        self.watch.set(True)
        self.quit.set(not g["over"])

    def clocks(self):
        if g := self.game:
            for above in (True, False):
                white = g["white_below"] != above
                put(self.times[above], time_left(g, white), ACCENT if g["runs"] is white else TEXT)
        for small, g in zip(self.small, self.places):
            if g:
                small.tick(g)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--site", default=lichess.SITE, help="another address, for tests")
    ap.add_argument("--folder", type=Path, help="games, settings and log go here instead, for tests")
    ap.add_argument("--place", help="where on the screen it opens, such as +100+50, for tests")
    a = ap.parse_args()
    ctypes.windll.shcore.SetProcessDpiAwareness(1)
    if Path(sys.executable).stem.lower().startswith("python"):          # not one of many Python windows in the taskbar
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("ARKIS.Lichess")
    os.environ.pop("PYTHONHOME", None)                                  # the launcher needs it for itself, not for what we start
    root = tk.Tk()
    icon = HERE.parent / "chess_engine" / "app" / "arkis.ico"
    if icon.exists():
        root.iconbitmap(default=str(icon))
    if a.place:
        root.geometry(a.place)
    Window(root, a.site, a.folder)
    root.mainloop()


if __name__ == "__main__":
    main()
