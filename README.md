<p align="center">
  <img src="assets/knight.png" alt="OpenKnight logo" width="128" height="128">
</p>

<h1 align="center">OpenKnight</h1>

**OpenKnight is a small local web app that learns a chess player's style from their public games and lets you play against it in your browser.**

In simple terms:

1. Enter a Chess.com username and download that player's public games (with your consent).
2. Train a model that learns which moves the player tends to choose.
3. Play chess against that style bot on a board in your browser.
4. Everything runs locally — no cloud, no account, and no data upload.

## Quick start

Install dependencies (compiler, CMake, curl, Python 3, Stockfish):

```bash
# Linux, macOS, or BSD (auto-detects OS/distro)
./scripts/install_deps.sh
```

```powershell
# Windows PowerShell
powershell -ExecutionPolicy Bypass -File .\scripts\install_deps_windows.ps1
```

Build and run:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/openknight-server
# open http://127.0.0.1:8080
```

On a fresh data folder, the bundled synthetic demo model is loaded automatically so you can play immediately. On Windows, build from an MSYS2 UCRT64 shell.

## More information

For more details, read the [OpenKnight Wiki](https://github.com/Hajjani/OpenKnight/wiki/Wiki).

- [`docs/API.md`](docs/API.md) — HTTP API reference.
- [`docs/FILE_FORMATS.md`](docs/FILE_FORMATS.md) — dataset/model/checkpoint formats and features.
- [`docs/LICENSES.md`](docs/LICENSES.md) — third-party licenses and distribution obligations.

## License

OpenKnight's own source code is released under the [MIT License](LICENSE).

Third-party components keep their own licenses:

- `nlohmann/json` — MIT, see [`third_party/nlohmann/LICENSE.MIT`](third_party/nlohmann/LICENSE.MIT)
- `cpp-httplib` — MIT, see [`third_party/httplib/LICENSE`](third_party/httplib/LICENSE)
- Stockfish — GPLv3, not bundled in this repository or release packages

See [`docs/LICENSES.md`](docs/LICENSES.md) for full distribution details.
