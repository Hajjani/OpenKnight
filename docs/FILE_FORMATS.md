# OpenKnight file formats

All integers and IEEE-754 floats are little-endian unless noted. Files are validated on load; checksum and limit failures reject the file.

## Dataset JSON (`openknight-dataset`, formatVersion 1)

Plain UTF-8 JSON, maximum 32 MB and 5,000 games on import (default max games for fetching is 300, configurable 1–2000).

```json
{
  "format": "openknight-dataset",
  "formatVersion": 1,
  "name": "My dataset",
  "player": "chesscom_username",
  "source": "chess.com-public-api | sample | import",
  "exportedAt": "2026-01-01T12:00:00Z",
  "dateRange": { "from": "2024-01-01", "to": "2024-03-31" },
  "filters": {
    "dateFrom": "", "dateTo": "", "color": "any",
    "timeClass": "all", "rated": "all", "result": "all",
    "opponent": "", "maxGames": 300
  },
  "stats": { "games": 2, "skipped": 0, "skipReasons": {} },
  "games": [
    {
      "uuid": "optional",
      "url": "optional",
      "white": "WhitePlayer",
      "black": "BlackPlayer",
      "playerColor": "white",
      "playerResult": "win",
      "result": "1-0",
      "timeClass": "rapid",
      "timeControl": "600",
      "rated": true,
      "eco": "C20",
      "rules": "chess",
      "endTime": 1710000000,
      "endedAt": "2024-03-10",
      "playerRating": 1500,
      "opponentRating": 1500,
      "opponent": "BlackPlayer",
      "pgn": "1. e4 e5 2. Bc4 Nc6 3. Qh5 Nf6 4. Qxf7#"
    }
  ]
}
```

Validation requires `playerColor` ∈ {`white`,`black`}, `playerResult` ∈ {`win`,`loss`,`draw`}, non-empty PGN movetext, and unique UUIDs when present. `pgn` may be plain movetext or full PGN with tag-pair headers and `{[%clk ...]}` comments (as returned by Chess.com); headers, comments and variations are stripped when tokenizing, max 20,000 characters per game. Games saved from a fetch store sanitized plain movetext. `source` and metadata are informational; training reads `player`, `games`, `filters`.

## Move features (`openknight-move-features-v1`, inputDim = 194)

Sparse one-hot/numeric features for one legal candidate move, computed from FEN and the legal move list without engine evaluation. Only non-zero indices are stored (up to 24 per move) in the model input.

| Range | Count | Group |
| --- | --- | --- |
| `[0, 6)` | 6 | moving piece type: P,N,B,R,Q,K |
| `[6, 13)` | 7 | captured piece type: P,N,B,R,Q,K,none |
| `[13, 18)` | 5 | promotion piece: none,N,B,R,Q |
| `[18, 82)` | 64 | from square a1..h8 |
| `[82, 146)` | 64 | to square a1..h8 |
| `[146, 154)` | 8 | flags: capture, en-passant, castle, double-push, promotion, pawn, development, centre-pawn |
| `[154, 169)` | 15 | delta file -7..7 |
| `[169, 184)` | 15 | delta rank -7..7 |
| `[184, 186)` | 2 | side to move: white,black |
| `[186, 188)` | 2 | imitated player colour: white,black |
| `[188, 191)` | 3 | ply bucket: opening ≤16, middle ≤60, endgame |
| `[191, 194)` | 3 | material phase: high ≥14, medium ≥6, low |

## Model file `.oknm` (magic `OKNM`, version 1)

Maximum size 8 MB. Layout:

```text
offset  size  content
0       4     magic "OKNM"
4       4     u32 format version = 1
8       4     u32 headerJsonLength (1..1,048,576)
12      N     UTF-8 JSON header (N = headerJsonLength)
12+N    4*H*(D+2)+4  weights as float32 little-endian
end-8   8     u64 FNV-1a-64 checksum over all preceding bytes
```

`D = inputDim = 194`, `H = hidden` (training restricts H to 8..128; loader accepts >0..512 and requires payload size to match exactly).

Weight order:

1. `W1`: `H * D` floats, row-major `[hidden][input]`
2. `b1`: `H` floats
3. `w2`: `H` floats
4. `b2`: 1 float

Inference: `score = b2 + Σ_j w2[j] * relu(b1[j] + Σ_k W1[j][k] * x[k])` over sparse features `x`. Legal moves are ranked by score; sampling uses softmax(score / temperature).

Header JSON:

```json
{
  "formatVersion": 1,
  "kind": "openknight-model",
  "meta": {
    "name": "My model",
    "player": "chesscom_username",
    "createdAt": "2026-01-01T12:00:00Z",
    "architecture": "mlp-ranking-softmax",
    "featureSpec": "openknight-move-features-v1",
    "inputDim": 194,
    "hidden": 48,
    "trainingGames": 120,
    "trainingExamples": 8421,
    "epochs": 10,
    "trainLoss": 1.23,
    "valLoss": 1.30,
    "trainAccuracy": 0.42,
    "valAccuracy": 0.38,
    "datasetName": "My dataset",
    "datasetSource": "chess.com-public-api",
    "filters": { "..." : "dataset filter object" },
    "trainingSettings": {
      "epochs": 10, "hidden": 48, "learningRate": 0.003, "batchSize": 64,
      "l2": 0.0001, "valSplit": 0.15, "seed": 1337, "checkpointEveryEpochs": 1
    },
    "notes": "Supervised imitation learning ..."
  }
}
```

Loading checks: signature, version, kind, header JSON, feature dimension = 194, finite weights, exact payload length, checksum. The UI checksum shown in model metadata is FNV-1a-64 (hex) of the whole file.

## Checkpoint file `.okck` (magic `OKCK`, version 1)

Maximum size 64 MB; self-contained for resuming training. Layout:

```text
magic "OKCK" (4) | u32 version=1 | u32 headerLen | header JSON
model weights (same order as .oknm)
Adam state: mW1, vW1, mb1, vb1, mw2, vw2 (float32 arrays), mb2, vb2 (float32), step (i64)
dataset/player metadata strings (u32 length + bytes, bounded):
  player (256), datasetName (512), datasetSource (256), filtersJson (262144)
u32 datasetGames, u32 exampleCount
for each example:
  u8 playerColor (0 white / 1 black)
  u16 target index
  u16 legalMoves count (1..256)
  legalMoves[count] as u16 compact moves:
      from(6 bits) | to(6) << 6 | promo(3) << 12  (promo: 0 none,1 N,2 B,3 R,4 Q)
  FEN string (u32 length + bytes, max 200)
u64 FNV-1a-64 checksum over all preceding bytes
```

Header JSON includes `kind: "openknight-checkpoint"`, `formatVersion: 1`, `config` (TrainConfig), `state` (epochsDone, globalStep, losses/accuracies, examplesTrained), and `model` metadata. The loader validates model/optimizer compatibility, exact example count, example bounds, finiteness, total size and checksum. Resume checks `settings.hidden` matches the checkpoint hidden size; `additionalEpochs` (1..200) is added to `epochsDone`, capped at 200 total.

## Import / export flow

- Dataset: export is the JSON above; import `POST /api/datasets/import/inspect` with raw JSON → preview + token valid 15 min → `POST /api/datasets/import?token=...`.
- Model: export is raw `.oknm` bytes; import inspect returns metadata preview + token → import saves `.oknm` under a new model id.
- Checkpoint: same inspect → token → import flow for `.okck` (new checkpoint id).

Rejected files return `400` (or `413` for oversized bodies) with an `{ "error": "..." }` JSON body; inspect tokens are single-use and kept in memory only.
