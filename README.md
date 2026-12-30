<p align="center"><img src="yin-yang.svg" width="160" alt="Yin and yang symbol"></p>

# Arkis: Yin & Yang Chess

ARKIS is two chess engines from one family. **Yang** is built to attack. **Yin** is built to hold, wait and grind. Each has its own neural net and its own search settings, and you can switch between them.

| | [ARKIS_Yang](ARKIS_Yang) | [ARKIS_Yin](ARKIS_Yin) |
|---|---|---|
| Character | The Magician | The Grinder |
| Meant to | take the initiative, sacrifice, go for the king | defend, keep the draw in hand, win long endgames |
| Net | `frank_1_apex_v3_final` | `frank++_atom` |
| Search | prunes less, so sharp lines stay alive | prunes more, so it sees deeper |
| Draws | avoids them | takes a fair one |

## The real yin and yang

Yin (陰) and yang (陽) come from ancient China. The words first meant the shady side and the sunny side of a hill. It is one hill, and as the sun moves, the shade and the light change places.

From there they grew into a way of seeing the world. Yin is the dark, quiet, yielding side; yang is the bright, active, pushing side. Night and day, winter and summer, rest and motion. Neither is good or evil, and neither is better.

Three ideas matter most:

- **They need each other.** There is no shade without light.
- **They turn into each other.** Midnight is where the day begins to return.
- **Each holds a seed of the other.** That is what the two dots in the symbol show: a little light in the dark, a little dark in the light.

## Yin and yang on the chessboard

Chess has always been a game of black and white, and of the same balance.

- **Yang is the attack:** open lines, tempo, a piece given up for the initiative.
- **Yin is the defence:** patience, structure, a small edge carried into the endgame.
- **One turns into the other.** An attack that runs out of force becomes a target. A good defence ends in a counterattack.
- **Each holds a seed of the other.** Yang still has to defend its king, and Yin still has to strike when the moment comes. Both engines share the same core, so neither is only one thing.

And, like the real ones, neither is plainly the stronger. In their first match of 400 fast games Yin finished 10 Elo ahead, with an error of 19 either way: too close to call. The different characters are the goal they are built towards; the games so far do not yet prove a difference in style.

## Try them

Each folder has the C++ source, the net and build instructions: [ARKIS_Yang](ARKIS_Yang), [ARKIS_Yin](ARKIS_Yin). Both speak UCI, so they run in Cute Chess, Arena, BanksiaGUI and other chess programs. Let them play each other.

`arkis-v10b.nnue` is an earlier ARKIS net, from before the two were split.

---

# The ARKIS Lichess bot

This program lets a chess engine play as a bot on [Lichess](https://lichess.org). It works with engines that speak UCI. It has a small window for Windows.

## Choosing the engine

Build Yang or Yin first (see above), or use any other UCI engine. The window asks for the engine the first time. Without the window, set it once; the program remembers it:

    python bot.py --set engine=C:/path/to/engine.exe

If your engine needs further UCI options, write them into a file `engine_options.txt` next to the program, one a line, such as `Contempt = 20`.

## What you need

- Windows
- Python 3.11 or newer
- The Python package in `requirements.txt`: `pip install -r requirements.txt`
- A UCI chess engine
- A new Lichess account that has never played a game

## How to start

Make a new Lichess account for the bot. Sign in with it in your browser. Then open `window.pyw`. It takes you through three steps:

1. Get the key. Lichess opens with the permission it needs already ticked. Press Create and copy the key.
2. Paste the key into the window.
3. Make the account a bot.

**Making an account a bot cannot be undone.** The account can then only play as a bot. Lichess only allows this for an account that has never played.

From then on, opening the window puts the bot online, and closing it takes the bot offline again. The window shows the running games: one on the big board, all of them on small ones; click a small board to see it large. It has switches for challenging other bots and for rated games, and buttons for the clock and for how many games it plays at once.

## Running without the window

    python bot.py

This uses the key that the window has saved. Type `offline` and press Enter to stop after the running games. Type `resign` to give them up and stop.

Change a setting with `--set NAME=VALUE`. You can use it more than once. The program keeps the change.

| Setting   | Default | Meaning |
|-----------|---------|---------|
| `engine`  | empty   | Path to the engine. Use the full path. |
| `rated`   | off     | Also play games that count for the rating. `rated=1` turns it on. |
| `seek`    | on      | Challenge other bots when nobody challenges it. `seek=0` turns it off. |
| `clock`   | `3+2`   | Time control of its own challenges: whole minutes + seconds per move. |
| `games`   | `4`     | How many games at once. Each has its own engine; they share the PC evenly. |
| `threads` | `0`     | Processor threads for all games together. `0` lets the program decide from what the PC can spare. |
| `level`   | `2500`  | Its guess of its own strength among bots. Used to pick opponents. It is corrected after each game against a bot. |

## What it does

- Accepts standard chess from 1+0 up to one hour, with at most 60 seconds increment.
- Declines other challenges and gives Lichess the matching reason: another variant, no clock, too fast, too slow, rated (unless switched on), or busy.
- Plays several games at once. A game that runs alone gets all the threads; when others begin, they share.
- Challenges other bots if `seek` is on, normally one every half minute. It waits longer the more it has challenged that day, asks nobody twice within two hours, and stops when Lichess's daily limit is reached.
- Thinks on the opponent's time.
- In a game without a clock it decides itself how long a move needs: until its choice has stood for three quarters of the time, 5 to 90 seconds.
- Carries on after a lost connection.
- Starts the engine again if it crashes.
- Checks the engine before it goes online, so that nobody waits for an engine that doesn't start.
- Saves each game as a PGN file with scores and clock times in the folder `games/lichess`.

It follows the rules in the [Lichess API documentation](https://lichess.org/api).

## Your key

- The key is saved on your PC in the `data` folder. Windows encrypts it for your Windows user (DPAPI).
- It is never written to the log.
- It needs only one permission: `bot:play`.
- Do not share the key or the `data` folder.

## Tests

    python test_bot.py

The tests run against a stand-in for Lichess on your own PC. They need no internet and no account.

They need an engine. Give its path in the environment variable `CHESS_ENGINE`:

    set CHESS_ENGINE=C:/path/to/engine.exe
    python test_bot.py

## Licence

No licence is given yet. All rights stay with the author.
