<p align="center">
  <img src="assets/knight.png" alt="OpenKnight logo" width="128" height="128">
</p>

<h1 align="center">OpenKnight</h1>

**OpenKnight is a small local web app that learns a chess player's style from their public games and lets you play against it in your browser.**

In simple terms:

1. Enter a Chess.com username and download that player's public games (with your consent).
2. Train a model that learns which moves the player tends to choose.
3. Play chess against that style bot on a board in your browser.
4. Everything runs locally on your computer — no cloud, no account, and no data upload.

OpenKnight is made of:

- **Frontend:** dependency-free HTML/CSS/ES modules served by the backend.
- **Backend:** C++17 (`cpp-httplib` + `nlohmann/json`) coordinating data retrieval, storage, training, model management and engine communication.
- **Style model:** C++17 supervised imitation-learning MLP over legal moves (no Python, no cloud).
- **Chess rules + analysis:** Stockfish via UCI, run as a separate replaceable process. Stockfish supplies legal moves/FEN progression and optional move-quality analysis; the style model only ranks legal moves.

See `docs/` for:

- [`docs/API.md`](docs/API.md) — HTTP API between the browser and the native C++ service.
- [`docs/FILE_FORMATS.md`](docs/FILE_FORMATS.md) — versioned dataset/model/checkpoint formats and feature layout.
- [`docs/LICENSES.md`](docs/LICENSES.md) — third-party licenses and distribution obligations.

## Quick start

Prerequisites: CMake ≥ 3.16, a C++17 compiler, `curl` on `PATH`, and Stockfish (GPLv3, not committed to this repository). The dependency scripts below install all of these for you.

### 1. Install dependencies

| Platform | Command |
| --- | --- |
| Linux (auto-detects distro) | `./scripts/install_deps_linux.sh` |
| macOS | `./scripts/install_deps_macos.sh` |
| BSD (auto-detects FreeBSD/OpenBSD/NetBSD/DragonFly) | `./scripts/install_deps_bsd.sh` |
| Windows (PowerShell) | `powershell -ExecutionPolicy Bypass -File .\scripts\install_deps_windows.ps1` |
| Any Unix (auto-detects OS) | `./scripts/install_deps.sh` |

What the scripts do:

- Install a C++17 compiler/build tools, CMake, `curl`, and Python 3 (optional, used by the integration tests).
- Install Stockfish through the native package manager when available; otherwise they call `scripts/fetch_engine.sh` (or `scripts/fetch_engine.ps1` on Windows) to download the official Stockfish binary into `.engines/`.
- **Linux:** detects the distribution from `/etc/os-release` and supports `apt`, `dnf`/`yum`, `pacman`, `zypper`, `apk`, `xbps`, `eopkg`, and `emerge`.
- **BSD:** detects FreeBSD (`pkg`), OpenBSD (`pkg_add`), NetBSD (`pkgin`), and DragonFly BSD (`pkg`).
- **macOS:** installs Xcode Command Line Tools if needed, then uses Homebrew (installing it if missing) or MacPorts.
- **Windows:** installs MSYS2 (via `winget` if missing) and the UCRT64 toolchain, then build from an MSYS2 UCRT64 shell.

You can also fetch only Stockfish manually:

```bash
./scripts/fetch_engine.sh      # Linux / macOS / BSD
# or, on Windows PowerShell:
.\scripts\fetch_engine.ps1
```

### 2. Build and run

```bash
# Configure and build the C/C++ components and frontend server
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# Run the app
./build/openknight-server
# open http://127.0.0.1:8080
```

On Windows, run the build commands from an **MSYS2 UCRT64** shell. If Stockfish is not found automatically, set `OPENKNIGHT_ENGINE` to its full path (or put it at `.engines/stockfish`).

On a fresh data folder the server seeds the bundled synthetic demo model (`samples/sample_model.oknm`), so you can play immediately. Load the bundled sample dataset in **Train & Data** to try the full lookup-free pipeline, or enter a Chess.com username.

Useful server options (`./build/openknight-server --help`):

| Option | Environment | Meaning |
| --- | --- | --- |
| `--host` | `OPENKNIGHT_HOST` | Bind address (default `127.0.0.1`) |
| `--port` | `OPENKNIGHT_PORT` | HTTP port (default `8080`) |
| `--data-dir` | `OPENKNIGHT_DATA_DIR` | Where datasets/models/checkpoints/stats live (default `./data`) |
| `--engine` | `OPENKNIGHT_ENGINE` | Path to a UCI chess engine (default auto-discover: `.engines/stockfish`, `engines/stockfish`, system paths, `PATH`) |
| `--root` | `OPENKNIGHT_ROOT` | Directory containing `frontend/` and `samples/` |

Other environment variables (useful for tests/mock servers): `OPENKNIGHT_CHESSCOM_BASE_URL`, `OPENKNIGHT_CHESSCOM_MIN_INTERVAL_MS` (default 500), `OPENKNIGHT_CHESSCOM_RETRY_MS` (default 2000), `OPENKNIGHT_CHESSCOM_MAX_ARCHIVES` (default 60, cap 120), `OPENKNIGHT_SAMPLE_DIR`.

The server binds to localhost by default and has no authentication. Do not expose it to an untrusted network.

## Using the app

### 1. Get player games (consent first)

1. Open **Train & Data** and enter a Chess.com username. **Look up** calls only the documented public endpoints `GET /pub/player/{user}` and `GET /pub/player/{user}/games/archives`. It shows the account name, profile metadata, available monthly archive count and archive date range.
   - Chess.com's API does not expose an exact total game count without reading monthly archives, so exact counts are known only after a consented download.
2. Review the filters: date range, player colour, time class (`bullet`/`blitz`/`rapid`/`daily`), rated/unrated, result, opponent substring, and max games to keep. The intended use is stated on the consent card.
3. Tick the explicit consent checkbox. Only then is **Download & validate games** enabled. The browser sends `consent: true`; the backend also rejects fetch requests without it.
4. The backend fetches only the documented public Chess.com API endpoints through the system `curl` binary (no scraping, no authentication, no bypassing access controls), with a minimum interval between requests, bounded retries on HTTP 429/503, response-size limits, and per-archive error reporting. Only standard chess games involving the player are kept; variants, malformed records and invalid PGNs are skipped and counted with reasons.
5. Downloaded games are held **in memory** (temporary, lost on server restart) and shown with game count, date range, filters, skipped reasons and a preview table. Saving is optional and separate: **Save dataset** confirms the name and writes a JSON file to `<data-dir>/datasets/`.
6. **Saved datasets** can be viewed, exported, trained from, or deleted at any time. The **Settings** tab shows the data folder, limits, and all stored counts.

The bundled synthetic sample (`samples/sample_dataset.json`) needs no lookup, no network and no consent.

### 2. Train a style model

**Train & Data → Train a style model** offers four sources: temporary downloaded/loaded games, a saved dataset, the bundled sample, or resume from a checkpoint.

- Training is **supervised imitation learning**, not reinforcement learning: for each position where the dataset's player was to move, the played move is the target among all legal moves (from Stockfish). The C++ model is a small MLP with 194 sparse hand-crafted move/position features and a conditional softmax over legal moves, optimised with mini-batch Adam and cross-entropy. Engine evaluations are never training targets.
- Configurable: epochs (1–200), hidden units (8–128), learning rate, batch size, L2, validation split, seed, checkpoint interval. Up to 25,000 positions are used per run.
- Progress UI shows phase, epoch, games/positions processed, metrics, errors, cancellable jobs, and generated checkpoints.
- Checkpoints (`.okck`) are self-contained snapshots (model, Adam state, training positions, progress) and can be resumed for additional epochs even after restarting the server. Training history is persisted.
- Final models (`.oknm`) store format version, architecture, feature spec, training date, player, game/position counts, dataset metadata, filters, training settings, metrics and checksum. See `docs/FILE_FORMATS.md`.
- Imports are size-limited, validated, checksum-checked and previewed before saving. Limits: dataset 32 MB / 5,000 games, model 8 MB, checkpoint 64 MB; import tokens expire after 15 minutes.

### 3. Play against the style bot

**Play** starts a game after you choose a model, colour, time control and bot settings:

- **Style strength (1–10)** and **style randomness (temperature)** control how sharply the bot concentrates on the style model's top-scoring legal moves. Higher strength = more deterministic/greedy; higher randomness = more exploration.
- **Move delay** adds artificial thinking time.
- **Analysis depth (0 = off)** controls optional Stockfish analysis for move labels and summaries; it never chooses the bot's move.
- **Allow practice undo**: when enabled, undo removes your last move and the bot reply. Using undo marks the game as practice, excluded from statistics by default.

Rules/legality: Stockfish supplies the legal move list for every position. The style model scores only those moves. Every chosen bot move is validated against the legal list again; if scoring or application ever fails, the backend plays a uniformly random **legal** fallback move. The engine path is configurable in **Settings** (`POST /api/engine/configure`). Any UCI engine that reproduces the Stockfish commands OpenKnight uses — `uci`, `isready`, `position fen ...`, `go depth N` with `info ... score cp|mate ... pv ...`, `bestmove`, `d` (`Fen:`) and `go perft 1` — can replace it.

UI features:

- Responsive Unicode chessboard; board themes (green/brown/blue/slate) plus custom light/dark square colours; solid/outline piece sets; coordinates toggle; legal-move highlights; optional hint; last-move and check highlights.
- Board orientation follows your colour; **Flip board** / `F` toggles it.
- Move list with per-move classification, captured pieces, clocks, turn/status, current result, checked/captured indicators.
- Resign (with confirmation dialog; API also requires `confirm: true`), draw offer/accept/decline, new game, rematch with same or swapped colours, timeout reporting.
- Pieces slide smoothly between squares after each move. After any move, Stockfish's rating for **both** your latest move and the bot's latest move appears as a small coloured symbol badge on the destination squares, in the status panel, in the move list, and in summaries: `!!` Brilliant (cyan-blue), `!` Great (blue), `★` Best (green), `✓` Good, `📖` Book, `?!` Inaccuracy (yellow), `?` Mistake (orange), `??` Blunder (red), `–` Unclassified (grey). Badges are shown only when Stockfish analysis classified the move; with analysis off/unavailable moves stay **Unclassified** rather than invented labels.
- A vertical evaluation stripe beside the board shows the current White/Black winning percentages (from Stockfish analysis, floored/ceilinged to 0–100%, with a compact eval like `+0.4` or `M2` and player/bot labels) and updates after each animated move. With analysis off/unavailable it shows a neutral striped bar and `off` rather than inventing an evaluation.
- Keyboard accessibility: Tab into the board, arrows/Home/End move focus, Enter/Space select/destination, Escape cancels; tab bar supports arrow keys; shortcuts `H` (hint), `U` (undo when enabled), `F` (flip), `Esc` (clear selection), ignored while typing or when a dialog is open.
- Loading, empty, error, success, small-sample and practice-game states are shown in-page.

Move classification: win% loss between the position before the move and after the reply, computed from Stockfish `go depth N` scores before and after (`winPercent = 50 + 50*(2/(1+exp(-0.00368208*cp)) - 1)`). Configurable thresholds map loss to Best/Great/Good/Inaccuracy/Mistake/Blunder; `Book` comes from a small built-in list of common opening move sequences; `Brilliant` adds a simple sacrifice heuristic. **These labels are approximate and vary by engine, depth and position; they are not Chess.com's proprietary labels.**

Post-game summary: result, reason, turning points (largest classification swings), per-side label counts, analysed-move count and notes; optional engine analysis depth is recorded. Summary is also available from **Models & Stats → Recent games**.

### 4. Statistics, models and datasets

**Models & Stats** lists style models with metadata, play/export/delete controls, and performance statistics:

- Overall bot win/draw/loss rates with the number of completed counted games.
- Breakdowns by model version and by model + bot settings (strength, randomness, analysis depth, time control).
- Groups with fewer than 20 games are flagged **Small sample** and carry a warning.
- Practice games (undo used) are excluded by default; a checkbox includes them explicitly.
- Counted games = finished non-practice games recorded in `stats.json`. Active/abandoned games and practice games are not in default stats. Forfeits/timeouts/resignations/draws count once finished; rematches create a separate new game.
- Recent-game details open a summary modal.

**Train & Data** doubles as the dataset/model/checkpoint manager: view, export, inspect-and-import, delete; training history is shown.

All user data stays under the local data folder. Nothing is uploaded to a server. Downloaded game data is only saved after the separate save confirmation; deleting a dataset, model, or checkpoint removes its file from the data folder.

## Build, test, package

### Build C/C++ components

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Targets: `openknight_core` (static library), `openknight-server` (web backend + static frontend), `openknight-samplegen` (sample data generator tool), `openknight_tests` (C++ unit tests).

### Run tests

```bash
cd build && ctest --output-on-failure
```

Or directly:

```bash
./build/openknight_tests
python3 tests/integration_test.py --server build/openknight-server --root .
```

- C++ unit tests cover: legal-move/inspection helpers and SAN resolution via a real Stockfish process, feature extraction, model inference/sampling, model save/load/corruption rejection, training convergence, validation and cancellation, checkpoint roundtrip/resume equivalence, analysis win% and classification thresholds/sacrifice heuristic, dataset parse/export/filter/validation, store roundtrip, and bundled sample model loading.
- Python integration tests start the real server against an in-process mock Chess.com API and real Stockfish; they cover lookup consent/errors/rate-limit retries, fetching/filtering/skip reasons, temporary vs saved datasets, import/export/delete, sample loading, training, models/checkpoints/resume, gameplay legality/hints/undo, resignation confirmation, draw offers, timeouts, rematch, statistics grouping/small samples, and frontend assets. Python standard library only. The integration test is skipped if Stockfish is missing.

### Package the app

```bash
./scripts/package.sh
# creates dist/openknight-0.1.0-linux-x86_64.tar.gz
```

The package contains the compiled `openknight-server`, `frontend/`, `samples/`, docs, license texts and `scripts/fetch_engine.sh`. It does **not** bundle Stockfish (GPLv3 third-party software); install Stockfish on the target or place it at `.engines/stockfish`. Run the packaged app from its extracted directory with `./openknight-server`.

## Implemented vs not implemented

Implemented:

- Chess.com public API lookup, explicit consent gating, filters, rate limiting, 429/503 retries, graceful errors, skipped-game reasons.
- Optional dataset saving, local storage, view/export/import/delete, size limits and previews.
- Sample synthetic dataset and seeded demo model for account-free use.
- C++ supervised imitation-learning trainer, checkpoints/resume, training history, versioned model files with metadata/checksum.
- C++ UCI engine integration (Stockfish) for legal moves, FEN progression and replaceable optional analysis; legality validation and legal fallback.
- Browser gameplay: board, smooth piece-move animation, themes/custom colours, piece sets, orientation/flip, coordinates, legal highlights, hints, moves, captures, clocks, draw/resign/rematch, practice undo, result and post-game summary, classification badges, and a winning-chances eval stripe beside the board.
- Statistics by model and settings with small-sample warnings and practice exclusion.
- Keyboard accessibility/shortcuts, responsive/mobile-friendly layout, loading/empty/error/success states.
- Unit tests and HTTP integration tests.

Not implemented / known limitations:

- No WebAssembly build; all C++ runs in the local backend service.
- No reinforcement learning or self-play training; training is supervised imitation learning only.
- No neural engine architecture beyond a small MLP over hand-crafted features.
- Exact available Chess.com game count is not known until archives are downloaded (API exposes monthly archives, not a precomputed total).
- `Book` classification uses a small built-in opening line list, not a full opening-book database.
- Piece sets are Unicode glyph variants, not external SVG piece packs.
- Downloaded datasets are held in memory only until saved; active games/jobs/temporary downloads are lost on server restart (saved datasets, models, checkpoints, history and stats persist).
- Move labels are heuristic and depend on engine/depth; with analysis disabled or engine errors moves stay Unclassified.
- No browser automation/E2E suite; frontend is exercised through HTTP asset checks and API integration tests.
- No authentication/TLS; intended for local use on `127.0.0.1`.
- Stockfish is not distributed with this repository; users/package distributors must comply with GPLv3 (see `docs/LICENSES.md`).

## Privacy and data handling

- Public Chess.com data is fetched only after explicit in-app consent.
- Downloads stay in server memory for the current run; saving a dataset is a separate confirmed action writing JSON under `<data-dir>/datasets/`.
- No telemetry, analytics, accounts, or external uploads. The only outbound network requests are to the configured Chess.com public API base URL (default `https://api.chess.com/pub`) via `curl`, and only after consent.
- To delete data, use the UI/API for datasets/models/checkpoints, or stop the server and remove files under the data folder (`stats.json`, `training_history.json`, `datasets/`, `models/`, `checkpoints/`).
=======
# OpenKnight
A local web app that trains a chess-style model from a player's public Chess.com games and lets you play against that style bot in your browser.
>>>>>>> 1b7844ba1efaa11331f2a60a1620da4381cdf376
