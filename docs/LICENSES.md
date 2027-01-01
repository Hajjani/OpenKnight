# Third-party software and license obligations

OpenKnight's own source code is released under the MIT License; see `LICENSE` in the repository root. Include that license text and copyright notice with source or binary distributions of OpenKnight. The third-party components below have their own terms; this document records them so obligations are not missed.

## Stockfish — GPLv3 (separate process, not linked)

- Project: https://github.com/official-stockfish/Stockfish
- License: GNU General Public License, version 3 (GPLv3). License text is present at `.engines/GPL-3.0.txt` / `.engines/COPYING.GPLv3` when fetched, and `scripts/fetch_engine.sh` copies Stockfish's `Copying.txt` next to the binary.
- How OpenKnight uses it: the backend launches Stockfish as an external executable and communicates over UCI stdin/stdout (two processes: rules and analysis). Stockfish is **not** linked into `openknight-server` or `openknight_core`.
- Distribution: Stockfish is **not** committed to this repository (`.engines/` and `engines/` are gitignored) and `scripts/package.sh` does not include it. `scripts/fetch_engine.sh` downloads it at the user's request from the official Stockfish releases.
- Obligations if you bundle or redistribute Stockfish (or a modified Stockfish) with an app package:
  - Provide the GPLv3 license text and copyright notices.
  - Provide the Corresponding Source for the exact Stockfish binary, or a written offer valid for at least three years as required by GPLv3 §6 (for non-commercial distribution, the offer must accompany the object code).
  - Mark modifications and keep them under GPLv3; do not impose additional restrictions on GPL rights.
  - Because OpenKnight invokes Stockfish as a separate program over a standard UCI interface, the style model and backend are separate works, but distributors should still review whether their combined package triggers GPLv3 obligations for the Stockfish component.
- Replaceability: an engine exposing the UCI commands OpenKnight uses (`uci`, `isready`, `position fen`, `go depth`, `info score cp|mate`, `bestmove`, plus Stockfish-style `d`/`go perft 1` for legal-move inspection) can be configured through `--engine`, `OPENKNIGHT_ENGINE`, or the Settings UI. Using a differently licensed engine does not change obligations for any Stockfish copy you distribute.

## nlohmann/json — MIT

- Files: `third_party/nlohmann/json.hpp`, license text `third_party/nlohmann/LICENSE.MIT`.
- Copyright (c) 2013-2022 Niels Lohmann.
- MIT requires including the copyright notice and permission notice in all copies or substantial portions of the software. Keep `third_party/nlohmann/LICENSE.MIT` with source and binary distributions (the packaged app includes it).

## cpp-httplib — MIT

- Files: `third_party/httplib/httplib.h`, license text `third_party/httplib/LICENSE`.
- Copyright (c) 2017 yhirose.
- MIT requires including the copyright notice and permission notice in all copies or substantial portions of the software. Keep `third_party/httplib/LICENSE` with source and binary distributions (the packaged app includes it).

## Data sources and content

- Chess.com public API (`https://api.chess.com/pub`): used only through the documented public endpoints. OpenKnight does not scrape pages, authenticate, or bypass access controls. Users are responsible for complying with Chess.com's API terms and for using downloaded public game data only as permitted; the app asks for explicit consent and does not redistribute downloaded games.
- Bundled sample dataset/model: synthetic data generated for this project (`samples/`). No real user's personal data is included.
- Board pieces: Unicode chess characters rendered with the system/browser font; no third-party piece image assets are bundled.
- Move classification naming resembles common chess-analysis vocabulary but OpenKnight's thresholds/heuristics are its own, not copied from Chess.com or Lichess code.

## System `curl`

The backend invokes the system `curl` binary for Chess.com HTTP(S) requests. curl is not bundled or linked; its license (curl license, MIT-like) applies to the user's installed copy. If you replace or bundle curl, include its license and notices.
