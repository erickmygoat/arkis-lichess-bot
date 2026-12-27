# ARKIS Lichess bot

This program lets a chess engine play as a bot on [Lichess](https://lichess.org). It works with engines that speak UCI. It has a small window for Windows.

## The engine is not included

The program was written for an engine called ARKIS. ARKIS is not part of this repository. You can use any UCI engine instead. The window asks for it the first time. Without the window, set it once; the program remembers it:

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
