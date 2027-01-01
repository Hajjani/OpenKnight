# OpenKnight HTTP API

The browser frontend is static HTML/CSS/JS served by the C++ `openknight-server`; all native functionality is reached over JSON HTTP endpoints under `/api/`. Requests/responses are UTF-8 JSON unless marked binary. Errors use `{ "error": "message" }` with an appropriate status (400 validation, 404 missing/expired, 409 conflict, 413 too large, 429/502 upstream Chess.com, 503 Stockfish unavailable). The server binds to `127.0.0.1:8080` by default.

Limits: request body max ~64 MB; dataset import 32 MB / 5,000 games; model import 8 MB; checkpoint import 64 MB; up to 25,000 training positions per run.

## Info and engine

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/info` | App version, data/root directories, engine status, sample availability, Chess.com config, limits, model architecture info. |
| POST | `/api/engine/configure` | Body `{"path":"/path/to/uci-engine"}`. Validates and starts rules + analysis engine processes. |

## Chess.com data (consent required)

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/chesscom/lookup?username=NAME` | Profile + monthly archive list only (`/pub/player/{u}`, `/pub/player/{u}/games/archives`). Returns `username`, `displayName`, `archiveCount`, `firstArchive`, `lastArchive`, `archives`, `availabilityNote`. Does not download games. |
| POST | `/api/chesscom/fetch` | Body `{"username":"...", "consent": true, "filters": {...}}`. `consent:true` is mandatory. Starts background job (`202` + `jobId`). |
| POST | `/api/sample/load` | Load bundled synthetic sample into the temporary store; starts a job. No consent/network needed. |
| GET | `/api/fetched/{fetchId}` | Summary + game previews for an in-memory download. |
| DELETE | `/api/fetched/{fetchId}` | Drop an in-memory download. |
| POST | `/api/datasets/save` | Body `{"fetchId":"...", "name":"..."}`. Persists a temporary download as dataset JSON. |

Filters object fields: `dateFrom`, `dateTo` (`YYYY-MM-DD`), `color` (`any|white|black`), `timeClass` (`all|bullet|blitz|rapid|daily`), `rated` (`all|rated|unrated`), `result` (`all|win|loss|draw`), `opponent` (substring), `maxGames` (1–2000).

Jobs (`GET /api/jobs/{id}`) return `type`, `state` (`running|completed|failed|cancelled`), `phase`, `message`, `progress` (0–100), counters (`archivesProcessed`, `matched`, `skipped`, etc.), `errors` and `result`. `POST /api/jobs/{id}/cancel` requests cancellation.

## Datasets

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/datasets` | List saved datasets. |
| GET | `/api/datasets/{id}` | Dataset detail + game previews (up to 100). |
| GET | `/api/datasets/{id}/export` | Download `openknight-dataset` JSON (attachment). |
| DELETE | `/api/datasets/{id}` | Delete saved dataset file. |
| POST | `/api/datasets/import/inspect` | Body raw JSON. Validates/parses, returns `token`, `preview`, `warnings`, `expiresInSec` (900). |
| POST | `/api/datasets/import?token=...` | Body optional `{"name":"..."}`. Saves inspected dataset under new id; token single-use. |

## Training, models, checkpoints

| Method | Path | Purpose |
| --- | --- | --- |
| POST | `/api/training/start` | Starts job (`202`). See body below. Only one training job at a time (409). |
| GET | `/api/training/history` | Persisted training history entries. |
| GET | `/api/models` | List models with metadata/checksum/size. |
| GET | `/api/models/{id}` | Model detail. |
| GET | `/api/models/{id}/export` | Download `.oknm` bytes. |
| DELETE | `/api/models/{id}` | Delete model file. |
| POST | `/api/models/import/inspect` | Body raw `.oknm` bytes → `token` + preview. |
| POST | `/api/models/import?token=...` | Save inspected model. |
| GET | `/api/checkpoints` | List checkpoints. |
| GET | `/api/checkpoints/{id}` | Checkpoint detail. |
| GET | `/api/checkpoints/{id}/export` | Download `.okck` bytes. |
| DELETE | `/api/checkpoints/{id}` | Delete checkpoint. |
| POST | `/api/checkpoints/import/inspect` | Body raw `.okck` bytes → `token` + preview. |
| POST | `/api/checkpoints/import?token=...` | Save inspected checkpoint. |

Training start body (fresh run):

```json
{
  "source": { "type": "sample" },
  "modelName": "My model",
  "settings": {
    "epochs": 10, "hidden": 48, "learningRate": 0.003, "batchSize": 64,
    "l2": 0.0001, "valSplit": 0.15, "seed": 1337, "checkpointEveryEpochs": 1
  }
}
```

`source.type` may be `sample`, `dataset` (`id`), `fetched` (`id`), or resume with `"resumeCheckpointId": "ck_..."` plus `"additionalEpochs": N` (1–200; hidden size fixed). Training is supervised imitation learning: replay PGNs through Stockfish to build legal-move lists, target = player's played move, conditional softmax cross-entropy with Adam.

## Games

| Method | Path | Purpose |
| --- | --- | --- |
| POST | `/api/game/new` | Start a game. Body: `{ "modelId": "mdl_...", "playerColor": "white|black|random", "settings": { "strength":1..10, "randomness":0..2, "moveDelayMs":0..5000, "analysisDepth":0..20, "allowUndo":false, "thresholds": { "best","great","good","inaccuracy","mistake","brilliant" } }, "timeControl": { "initialSec":0.., "incrementSec":0..180 } }`. Returns full game state. |
| GET | `/api/game/{id}` | Current authoritative state (FEN, legalMoves, turn, clocks, moves, classifications, current `evaluation` winning chances, summary, result). |
| POST | `/api/game/{id}/move` | Body `{"from":"e2","to":"e4","promotion":"q"}`. Validates legal move via Stockfish, applies, runs bot reply (if active/bot's turn) and optional analysis. |
| POST | `/api/game/{id}/undo` | Only when `allowUndo` was enabled; removes player's last move + bot reply; marks game practice. |
| POST | `/api/game/{id}/resign` | Requires body `{"confirm": true}`; otherwise 400. |
| POST | `/api/game/{id}/draw` | Body `{"action":"offer"|"accept"|"decline"}`. Offers may be answered by the player or bot. |
| POST | `/api/game/{id}/rematch` | Body `{"swapColors": false|true}`. Starts a new game with same model/settings; requires finished previous game. |
| POST | `/api/game/{id}/hint` | Style-model highest-scoring legal move (no engine search); marks random-legal fallback if scoring fails. |
| POST | `/api/game/{id}/timeout` | Reports elapsed clock; finishes game on time if a clock is enabled and expired. |

Server-side clocks are authoritative; the UI ticks locally and reports timeout. Bot move delay is implemented by the server delaying the reply (or returning after delay) as configured. Every bot move is validated against Stockfish's legal move list with random-legal fallback.

Move records include `uci`, `san`, `by` (`player|bot`), `ply`, `fenAfter`, and `classification` (`{classified,label,winBefore,winAfter,loss,bestUci,...}`). Labels: `Brilliant`, `Best`, `Great`, `Good`, `Book`, `Inaccuracy`, `Mistake`, `Blunder`, or `Unclassified` when analysis is off/failed.

Game state also includes `evaluation`: `{available, source, whiteWinPct, blackWinPct, whiteCp, mateForWhite, depth}` giving the current Stockfish winning chances from White's perspective for the sidebar eval stripe. `source` is `stockfish` (current cached analysis), `start` (50/50 initial position), `result` (terminal fallback), `analysis-disabled`, or `unavailable`; `available` is false when analysis is off/failed and the percentages remain neutral 50/50.

## Statistics

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/stats?includePractice=0|1` | Overall W/D/L from the bot perspective, counts of stored vs practice games, groups by model and by model+settings, small-sample flags (<20), recent games. |
| GET | `/api/stats/games/{gameId}` | Stored game record including PGN, moves and post-game summary (turning points, label counts, notes). |
