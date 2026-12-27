"""
ARKIS on Lichess: the window. Open it with a double click ("ARKIS on Lichess" in the project folder).

First it leads through the account: get the key, paste it, make the account a bot. From then on, opening the window puts
ARKIS online and closing it takes ARKIS offline again; it shows the running game and has the switches for challenging
other bots and for rated games. Everything that needs the internet runs beside it, so the window never hangs.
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
CLOCKS = ("1+1", "3+2", "5+3", "10+5")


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


class Window:
    def __init__(self, root: tk.Tk, site: str = lichess.SITE, folder: Path | None = None):
        self.root, self.site = root, site
        self.data, self.games = folder or lichess.DATA, folder / "games" if folder else bot.GAMES
        self.settings = bot.Settings.load(self.data / "settings.json")
        self.zoom = root.winfo_fpixels("1i") / 96       # Windows's scaling of the screen
        self.bot: bot.Bot | None = None
        self.game: dict | None = None                   # player.Game.view() of the game it shows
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
        self.playing, self.game, self.news = True, None, deque(maxlen=40)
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
        self.option(card, "Challenge other bots", "When nobody plays it, ARKIS asks another bot for a game.", "seek")
        row = tk.Frame(card, bg=CARD)
        row.pack(fill="x", pady=(0, 8))
        self.clock_buttons = {}
        for clock in CLOCKS:
            self.clock_buttons[clock] = b = Button(row, clock, lambda c=clock: self.change("clock", c), main=clock == self.settings.clock, small=True)
            b.pack(side="left", padx=(0, 6))
        self.option(card, "Rated games", "They count for its rating. Leave this off for the first games.", "rated")
        news = tk.Frame(left, bg=BACK, width=self.px(320), height=self.px(172))
        news.pack(fill="both", expand=True, pady=(12, 8))
        news.pack_propagate(False)
        self.news_label = self.text(news, "", 9, DIM, wrap=316, side="bottom")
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
        self.thoughts = self.text(right, "", 10, DIM, wrap=370, pady=(8, 8))
        row = tk.Frame(right, bg=BACK)
        row.pack(fill="x")
        self.watch = Button(row, "Watch on Lichess", lambda: webbrowser.open(f"{self.site}/{self.game['id']}"), small=True)
        self.watch.pack(side="left", padx=(0, 6))
        self.quit = Button(row, "Give up this game", self.give_up, small=True)
        self.quit.pack(side="left")
        self.watch.set(False)
        self.quit.set(False)
        self.go_online()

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
        for clock, button in self.clock_buttons.items():
            button.set(main=clock == self.settings.clock)
        if self.bot:
            self.bot.shy.clear()                        # who said no to the old kind of game may like the new one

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

    def go_offline(self):
        self.bot.go_offline()
        self.switch.set(False, "Goes offline after this game" if self.game and not self.game["over"] else "Going offline...")

    def choose_engine(self):
        file = filedialog.askopenfilename(parent=self.root, title="Choose a chess engine (UCI)", filetypes=[("Programs", "*.exe"), ("All files", "*.*")])
        if file:
            self.change("engine", file)
            self.go_online()

    def give_up(self):
        if messagebox.askyesno("ARKIS on Lichess", "Give up the running game? ARKIS loses it.", parent=self.root):
            self.bot.give_up()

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
            running = self.game and not self.game["over"]
            answer = running and messagebox.askyesnocancel("ARKIS on Lichess", "A game is running.\n\nYes: ARKIS plays it to the end, then the window closes.\nNo: ARKIS gives it up, and the window closes now.", parent=self.root)
            if answer is None:
                return
            self.closing = True
            self.bot.go_offline(at_once=bool(running) and not answer)
            self.switch.set(False, "Closes after this game" if answer else "Closing...")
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
        elif kind == "game" and (not self.game or self.game["over"] or self.game["id"] == what["id"]):
            self.show_game(what)
        elif kind == "over" and self.game and self.game["id"] == what.id:
            self.show_game(what.view())
        elif kind == "me":
            self.me = what
            b = self.bot
            self.record.config(text=f"Since it went online: {b.won} won, {b.drawn} drawn, {b.lost} lost" if b else "")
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

    def show_game(self, g):
        self.game = g
        self.board.show(g["fen"], g["last"], g["white_below"])
        for above in (True, False):
            self.names[above].config(text=g["names"][g["white_below"] != above])
        if g["over"]:
            mine = {"1-0": 1, "0-1": -1, "1/2-1/2": 0}.get(g["result"])
            mine = mine if mine is None or g["white_below"] else -mine
            words, color = {None: ("Not played", DIM), 1: ("ARKIS won", GOOD), 0: ("A draw", TEXT), -1: ("ARKIS lost", BAD)}[mine]
            self.thoughts.config(text=f"{words} ({g['reason']})", fg=color)
        else:
            self.thoughts.config(text=f"{g['score']}   depth {g['depth']}   {g['line']}" if g["score"] else "Thinking...", fg=DIM)
        self.watch.set(True)
        self.quit.set(not g["over"])

    def clocks(self):
        g = self.game
        for above in (True, False):
            words, color = "", None if not g else g["white_below"] != above
            if g and g["clock_name"] != "no clock":
                left = max(0.0, g["clock"][color] / 1000 - (time.monotonic() - g["at"] if g["runs"] is color else 0))
                words = f"{int(left // 60)}:{int(left % 60):02}" + (f".{int(left * 10 % 10)}" if left < 20 else "")
            if self.times[above]["text"] != words:
                self.times[above].config(text=words, fg=ACCENT if g and g["runs"] is color else TEXT)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--site", default=lichess.SITE, help="another address, for tests")
    ap.add_argument("--folder", type=Path, help="games, settings and log go here instead, for tests")
    a = ap.parse_args()
    ctypes.windll.shcore.SetProcessDpiAwareness(1)
    ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("ARKIS.Lichess")
    root = tk.Tk()
    icon = HERE.parent / "chess_engine" / "app" / "arkis.ico"
    if icon.exists():
        root.iconbitmap(default=str(icon))
    Window(root, a.site, a.folder)
    root.mainloop()


if __name__ == "__main__":
    main()
