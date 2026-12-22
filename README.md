# PokerTrainer

**Sharpen your 6-max No-Limit Hold'em against five very different opponents, with a training advisor at your side.**

PokerTrainer is a standalone Windows desktop app. You play against five AI bots while the advisor breaks down the odds at every decision. It also flags your costliest mistakes and logs each hand in a format that's easy to review later.

## Download and play

1. Download `poker_trainer.exe` from the [latest release](https://github.com/Joeb1603/PokerTrainer/releases/latest).
2. Run it. There's nothing to install, and no extra runtimes are needed.
3. Play a six-seat game with no rebuys. The default starting stack is 2,000 chips (100 big blinds) at blinds of 10/20.

Hand logs are saved to a `logs` folder inside the folder you launch the app from, so run it from somewhere you can write files.

The executable isn't code-signed, so Windows SmartScreen may warn you the first time you run it. Choose **More info**, then **Run anyway**.

**Requirements:** Windows and a graphics driver supporting OpenGL 3.0. Built and tested on Windows 11.

## Features

The downloadable [Windows release v1.2.0](https://github.com/Joeb1603/PokerTrainer/releases/tag/v1.2.0) includes the classic five bots, range-based advice, advice against player types and solver mode. Build [the current source](#build-from-source) for the New Game screen, tournaments and antes, random personalities with optional style labels, showdown and folded-card improvements, the hand-specific explanations for advisor metrics, quiz mode, keyboard shortcuts, skipping to the end of a folded hand, and stacks and last actions at each seat. The sections below describe that source build.

### Starting a game

On the **New Game** screen, choose the starting big blind, stack size in big blinds, and whether to randomize bot personalities.

- **Freezeout** keeps the blinds fixed throughout the session.
- **Tournament** raises the blinds after a chosen number of hands or minutes. Pick Standard, Turbo, or Hyper, or edit individual levels. You can enable per-player antes or a big-blind ante. The table shows the current and upcoming levels, and blind increases take effect when the next hand starts. With timed levels, use **Pause clock** to hold the current level.

During play, **New Session** opens the setup screen. **Cancel** resumes the current game. **Start** begins a new session and discards any unfinished hand.

### The table
- 6-max table with Hero at the bottom center, rendered with Dear ImGui and GLFW
- 4-color deck, so suits are easy to tell apart at a glance
- Live main and side pot display, showing who is eligible for each pot
- Fold, check, call, bet, raise and all-in controls, with a raise slider and quick-bet sizes (Min, 25%, 50%, 75%, Pot, All-In) that match the advisor's sizes, and the bet shown as a percentage of the pot
- Your current hand named from the flop onward, such as `Two Pair, Aces and Kings`
- **Play GTO** plays the Baseline recommendation in one click. Selecting a player-type line changes the button to **Play vs Nit**, **Play vs Station** or **Play vs Maniac**.
- **Fold Early** button that skips the wait: bots act without their delay, and you fold when action reaches you, unless you could check for free
- **Skip to Result** button (or **Space**) once you've folded, which plays the rest of the hand at once
- Each seat shows its stack in chips and big blinds, and its latest action on the street
- Adjustable bot speed or instant play, and a pause after each hand (press **Space** or click **Next Hand**)
- Keyboard shortcuts: **F** folds, **C** checks or calls, **R** bets or raises the slider amount, **1**-**4** set the 25%, 50%, 75% and Pot sizes, and **G** plays the advice. **F** does nothing when you could check for free.
- **Reveal Bot Hands** button at the end of a hand, including bots that folded
- Your own cards stay on the table, dimmed, after you fold, for the rest of the hand
- At showdown, the table lists the ranks of the best five cards for each hand that reaches showdown. Payouts identify split pots and explain when a kicker decided the winner.

### The poker engine
- Fisher-Yates shuffle, implemented directly in the deck code
- Hand ranking powered by [phevaluator](https://github.com/HenryRLee/PokerHandEvaluator)
- TDA-style handling of short all-ins: a short all-in doesn't reopen betting for players who have already acted
- Multi-way side pot calculation and payouts
- Button rotation, heads-up blind rules, minimum raise sizing and freezeout bust-outs

### The bots

| Bot | Style |
|---|---|
| **Nit** | Plays about the top 12% of hands, needs a clear equity margin to continue and rarely bluffs |
| **Loose** | Plays about the top 55% of hands, calls with any pair or draw and bluffs often |
| **GTO** | The baseline: positional charts, Monte Carlo equity, Minimum Defense Frequency and board-based bet sizing |
| **WildGTO** | Starts from the GTO move, then overrides it 20% of the time with an aggressive or loose play |
| **Shifter** | Secretly becomes one of the other four at the start of each hand |

#### Random personalities
Enable **Random personalities** during setup, or tick it in the sidebar for the next session. At the start of that session, the five bots get new first names, new places at the table and five different playing styles, drawn from a pool of 13: the five above plus these eight.

| Style | How it plays |
|---|---|
| **TAG** | Tight and aggressive: plays about one hand in seven, tighter early and wider late, and continuation-bets often |
| **LAG** | Loose and aggressive: plays about one hand in four, raises rather than calls, and bets bigger |
| **Station** | Limps and calls with most hands and any pair or draw, and rarely bets without a strong hand |
| **Maniac** | Raises big with most hands, bluffs more often than not, and re-raises light |
| **Rock** | Even tighter than the Nit and never bluffs, but calls a big bet with a good one-pair hand |
| **Trapper** | Checks and calls its strongest hands on the flop and turn, then springs a raise |
| **Bully** | Opens to 3.5 BB, 3-bets big and overbets, up to twice the pot on the river |
| **Tilter** | Plays like the TAG, until it loses 30 BB in a hand: then plays like the Maniac for eight hands |

By default, the table shows each bot’s name and hides its style so you can practice reading it. With a random lineup in play, tick **Show styles** in the sidebar to see each bot’s style beside its stack. The Shifter and Tilter labels show their public personalities and keep their current behavior hidden.

The session summary reveals the lineup, and the hand log labels each bot with its name and style (for example, `Marta:LAG`). The app remembers your game setup and **Random personalities** preference in `poker_trainer_settings.json`.

Bots can't cheat. They decide using a sanitized view of the game that contains no opponent hole cards.

### The training advisor
A toggleable panel that analyzes every decision you face:
- **The numbers:** your equity against the opponents' estimated ranges, plus pot odds, Minimum Defense Frequency (MDF) and Stack-to-Pot Ratio (SPR). Hover over each number for an explanation of the current hand. The equity tooltip also shows your equity against one random hand per opponent still in the pot (5,000 Monte Carlo rollouts).
- **Estimated ranges:** each opponent's range is inferred from the public betting, preflop through the river, using positional charts, answers to 3-bets and 4-bets, and push/fold tables for stacks of 15 BB or less
- **The options:** estimated EV for folding, checking or calling, raising 25%, 50%, 75% or Pot, and all-in, with a tooltip on each bet or raise showing how often opponents are expected to fold or raise, and your equity when called
- **The recommendation:** a best action, such as `RAISE to 150 (75% Pot)`
- **The reasoning:** a short rationale covering position, preflop range tier, board texture and equity vs. pot odds

The advisor gives heuristic estimates against assumed ranges, not solver output. Its EV figures and "GTO" recommendations are training estimates, not true game-theory-optimal solutions. The EV model decides whether to bet, and a rule based on board texture and hand strength chooses the size.

### Advice against player types
The **Advice:** selector switches the panel between Baseline (a solid regular, the default) and three types: **Nit**, **Station** (a calling station) and **Maniac**. Each line answers the question "what if every opponent played like this?", with tooltips explaining the type and why the advice changes, such as bluffing a Nit more or value betting a station thinner and bigger. A **Versus types** table shows all three lines at once.

The types are generic and applied to every opponent; they are not reads on any particular bot. Mistakes are always judged against the Baseline advice.

### Quiz mode
Tick **Quiz mode** in the sidebar to test yourself. The advice stays hidden until you act, then each decision is graded against the Baseline recommendation: what you did, what was advised, the estimated cost in EV and why. A running score counts the decisions you played as advised.

### Solver mode
An optional **Solver mode** checkbox runs an equilibrium solver (Discounted CFR) in the background on heads-up postflop decisions and shows its action frequencies and EVs for your hand, with a progress bar and a time budget slider (2-30 s, or up to 120 s on the strongest machines). What it can solve depends on your machine:

| Tier | Needs | Solves |
|---|---|---|
| River | 2 threads, 1 GB free | river decisions |
| Turn | 4 threads, 4 GB free | turn and river, plus an approximate flop (no river betting) |
| Flop | 8 threads, 8 GB free | the full flop tree too, when it fits in memory and the budget is 120 s |

Preflop and multiway pots, and spots where your opponent is all-in, keep the heuristic advice with a note saying why. **Play GTO** follows the solver when the advisor is visible, Baseline is selected, and the finished solve is close enough to converged (within three times its target exploitability); otherwise it plays the heuristic advice.

It's an approximate solver: simplified bet sizes, assumed ranges, and a time limit. Treat its output as a guide, not the true equilibrium.

### Hand history and session logs
Both logs are JSONL, with one compact JSON object per line, so they're easy to analyze with scripts or paste into an LLM.

- `hand_history.jsonl` records every completed hand, including posted blinds, streets, actions and winners
- `session_summary.jsonl` summarizes each game. Tournament summaries also include the blind schedule, level reached and finishing place when available. A shared `session_id` links hands to their session.
- When your choice falls at least 1 BB of estimated EV short of the advisor's recommendation, the sidebar flags the street, your action, the Baseline recommendation and the estimated cost, with the reason when you hover over it. The hand’s `hero_mistakes` entry records the equity, pot odds and rationale. Folding when you could check for free is also flagged.

## Known limitations

- When betting is closed by an all-in, the remaining board cards appear together rather than street by street.
- If you quit mid-hand, the session's `hands` count can be one higher than the number of logged hands.
- In tournaments, pot odds and short-stack push/fold advice account for antes. Opening and 3-bet charts still assume a game without antes.
- Solver mode's full flop solve needs a fast machine with lots of memory and a 120 s budget; shorter budgets use an approximate flop tree without river betting.

## Build from source

You'll need CMake 3.25 or newer and MSVC with C++20 support. Dependencies are fetched automatically.

```powershell
git clone https://github.com/Joeb1603/PokerTrainer.git
cd PokerTrainer
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The two main programs are:

- `build\Release\poker_trainer.exe`: the desktop app, which accepts `--seed N` for a repeatable game, `--log-dir DIR` to choose where logs go, `--random-personalities on|off` to set that option for one run, `--show-styles` to start with style labels visible for a random lineup, and `--settings PATH` to keep the settings file elsewhere
- `build\Release\poker_cli.exe`: a headless test harness for the engine, with `--games N`, `--seed S` and `--verbose`

For example, to start a tournament with Turbo blinds advancing every ten hands, run this from the checkout after building on Windows:

```powershell
.\build\Release\poker_trainer.exe --mode tournament --preset turbo --level-hands 10 --skip-setup
```

The build also produces developer tools: `advisor_bench` (scores the advisor against the solver on the spots in `tools/bench`), `advisor_matchup` (plays the player-type advice lines against the bots), `solver_cli` (runs a single solve), and the generators for the preflop equity and push/fold tables.

On Linux, install the X11 and OpenGL development packages (for example `libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev`), configure with `-DGLFW_BUILD_WAYLAND=OFF -DCMAKE_BUILD_TYPE=Release`, and run the tests under `xvfb-run` if there's no display. Windows is the supported platform; Linux is used for development and testing.

## Project layout

The game logic knows nothing about the GUI. The app talks to it only through `IGameController`, so the front end could later be replaced, for example by a web server, without changing the engine.

| Path | Contents |
|---|---|
| `src/core` | Cards, deck and hand evaluation |
| `src/engine` | Game state machine, side pots and sanitized player views |
| `src/equity` | Monte Carlo equity calculator |
| `src/strategy` | Preflop positional charts and push/fold tables |
| `src/bots` | Shared heuristic engine and bot personalities |
| `src/range` | Combos, weighted ranges, range equity and the range model |
| `src/solver` | Discounted CFR postflop solver, betting trees and hardware tiers |
| `src/advisor` | Training advisor and its preflop charts |
| `src/logging` | Hand history and session loggers |
| `src/controller` | `IGameController`, the local game loop and the background solver service |
| `src/app` | Dear ImGui front end |
| `tools` | Command-line test harness, advisor bench and matchups, solver CLI and table generators |
| `docs` | Advisor upgrade decision log |
| `tests` | GoogleTest suite |

## Built with

[Dear ImGui](https://github.com/ocornut/imgui) · [GLFW](https://www.glfw.org/) · [phevaluator](https://github.com/HenryRLee/PokerHandEvaluator) · [nlohmann/json](https://github.com/nlohmann/json) · [GoogleTest](https://github.com/google/googletest)

Their licences are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
