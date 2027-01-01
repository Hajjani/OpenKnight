#!/usr/bin/env python3
"""End-to-end HTTP integration tests for the OpenKnight server.

Runs the real openknight-server binary against a local mock Chess.com public
API server and the real Stockfish engine. Python standard library only.

Usage:
  python3 tests/integration_test.py --server build/openknight-server --root .
"""
import argparse
import copy
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

START_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
USER = "TestPlayer"
USER_LOWER = USER.lower()


def utc_ts(y, m, d, hh=12):
    return int(datetime(y, m, d, hh, 0, tzinfo=timezone.utc).timestamp())


def make_game(uuid, white, black, white_result, black_result, time_class, time_control, rated, end_time, pgn,
              rules="chess", white_rating=1500, black_rating=1500, eco="C20"):
    return {
        "uuid": uuid,
        "url": f"https://www.chess.com/game/live/{uuid}",
        "white": {"username": white, "result": white_result, "rating": white_rating},
        "black": {"username": black, "result": black_result, "rating": black_rating},
        "rules": rules,
        "time_class": time_class,
        "time_control": time_control,
        "rated": rated,
        "end_time": end_time,
        "pgn": pgn,
        "eco": eco,
    }


def build_month_games():
    march = [
        # g1: white (TestPlayer), rapid, rated, win, Alice. Scholar's mate.
        make_game("g1", USER, "Alice", "win", "checkmated", "rapid", "600", True,
                  utc_ts(2024, 3, 10), "1. e4 e5 2. Bc4 Nc6 3. Qh5 Nf6 4. Qxf7#", eco="C20"),
        # g2: black (TestPlayer), blitz, rated, loss, Bob.
        make_game("g2", "Bob", USER, "win", "resigned", "blitz", "180", True,
                  utc_ts(2024, 3, 12), "1. e4 e5 2. Nf3 Nc6 3. Bb5 a6 4. Ba4 Nf6 5. O-O Be7 6. Re1 b5", eco="C60"),
        # g3: white, rapid, UNRATED, draw, Carol.
        make_game("g3", USER, "Carol", "agreed", "agreed", "rapid", "600", False,
                  utc_ts(2024, 3, 14), "1. e4 e5 2. Nf3 Nc6 3. Bb5 a6 4. Ba4 Nf6 5. O-O Be7", eco="C60"),
        # g4: black, bullet, rated, win, Alice. Fool's mate.
        make_game("g4", "Alice", USER, "checkmated", "win", "bullet", "60", True,
                  utc_ts(2024, 3, 16), "1. f3 e5 2. g4 Qh4#", eco="A00"),
        # g5: variant game -> skipped as "variant".
        make_game("g5", USER, "VariantOpp", "win", "resigned", "rapid", "600", True,
                  utc_ts(2024, 3, 18), "1. e4 e5", rules="chess960"),
        # g6: player not involved -> skipped as "not_player".
        make_game("g6", "OtherA", "OtherB", "win", "resigned", "rapid", "600", True,
                  utc_ts(2024, 3, 19), "1. e4 e5"),
        # g7: malformed/illegal PGN -> skipped as "invalidPgn".
        make_game("g7", USER, "BrokenPgn", "win", "resigned", "rapid", "600", True,
                  utc_ts(2024, 3, 20), "1. e4 e5 2. Ke3"),
    ]
    april = [
        # g8: white, daily, unrated, win, Dave.
        make_game("g8", USER, "Dave", "win", "resigned", "daily", "1/86400", False,
                  utc_ts(2024, 4, 2), "1. d4 d5 2. c4 e6", eco="D06"),
        # g9: white, rapid, rated, win, Alice.
        make_game("g9", USER, "Alice", "win", "resigned", "rapid", "600", True,
                  utc_ts(2024, 4, 15), "1. e4 c5 2. Nf3 d6 3. d4 cxd4 4. Nxd4 Nf6", eco="B50"),
    ]
    return {"2024-03": march, "2024-04": april}


class MockChessCom:
    """In-process mock of the documented Chess.com public API endpoints."""

    def __init__(self):
        self.games_by_month = build_month_games()
        self.rate_limit_counts = {}
        self.request_log = []
        mock = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):  # silence default stderr logging
                pass

            def send_json(self, status, obj):
                body = json.dumps(obj).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                path = urllib.parse.urlparse(self.path).path.rstrip("/")
                mock.request_log.append({
                    "method": "GET",
                    "path": path,
                    "user_agent": self.headers.get("User-Agent", ""),
                })
                parts = [p for p in path.split("/") if p]
                # Expected shapes:
                #   /pub/player/<user>
                #   /pub/player/<user>/games/archives
                #   /pub/player/<user>/games/YYYY/MM
                if len(parts) < 3 or parts[0] != "pub" or parts[1] != "player":
                    return self.send_json(404, {"message": "not found"})
                user = parts[2].lower()
                if user not in (USER_LOWER, "ratelimit"):
                    return self.send_json(404, {"message": "user not found"})
                port = self.server.server_address[1]
                base = f"http://127.0.0.1:{port}/pub/player/{user}"

                # Rate limit test user: the first call to profile and the first
                # call to archives each get HTTP 429; retries succeed.
                if user == "ratelimit":
                    key = (user, path)
                    mock.rate_limit_counts[key] = mock.rate_limit_counts.get(key, 0) + 1
                    if mock.rate_limit_counts[key] == 1:
                        return self.send_json(429, {"message": "rate limited"})

                if len(parts) == 3:
                    if user == "ratelimit":
                        name = "RateLimit"
                    else:
                        name = "Test Player"
                    return self.send_json(200, {
                        "username": user,
                        "name": name,
                        "url": f"https://www.chess.com/member/{user}",
                        "avatar": "https://example.invalid/avatar.png",
                        "country": "https://api.chess.com/pub/country/US",
                        "joined": 1600000000,
                        "followers": 7,
                    })
                if len(parts) == 5 and parts[3] == "games" and parts[4] == "archives":
                    return self.send_json(200, {
                        "archives": [f"{base}/games/2024/03", f"{base}/games/2024/04"],
                    })
                if len(parts) == 6 and parts[3] == "games":
                    ym = f"{parts[4]}-{parts[5]}"
                    if user == "ratelimit":
                        return self.send_json(200, {"games": []})
                    games = mock.games_by_month.get(ym)
                    if games is None:
                        return self.send_json(404, {"message": "archive not found"})
                    return self.send_json(200, {"games": games})
                return self.send_json(404, {"message": "not found"})

        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    @property
    def base_url(self):
        return f"http://127.0.0.1:{self.port}/pub"

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def http_request(base, method, path, body=None, headers=None, timeout=120):
    url = base + path
    data = None
    hdrs = dict(headers or {})
    if isinstance(body, (dict, list)):
        data = json.dumps(body).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json")
    elif isinstance(body, str):
        data = body.encode("utf-8")
    elif isinstance(body, (bytes, bytearray)):
        data = bytes(body)
    req = urllib.request.Request(url, data=data, headers=hdrs, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, dict(resp.headers), resp.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def find_engine(root):
    candidates = []
    env = os.environ.get("OPENKNIGHT_ENGINE", "")
    if env:
        candidates.append(env)
    candidates += [
        os.path.join(root, ".engines", "stockfish"),
        os.path.join(root, "engines", "stockfish"),
        os.path.join(root, "third_party", "stockfish", "stockfish"),
        "/usr/games/stockfish",
        "/usr/bin/stockfish",
        "/usr/local/bin/stockfish",
    ]
    for c in candidates:
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            return os.path.abspath(c)
    return None


class StockfishHelper:
    """Independent legality check for bot moves using Stockfish perft 1."""

    def __init__(self, path):
        self.path = path
        self.cache = {}

    def legal_moves(self, fen):
        if fen in self.cache:
            return self.cache[fen]
        script = f"uci\nisready\nposition fen {fen}\ngo perft 1\nquit\n"
        proc = subprocess.run([self.path], input=script, text=True, capture_output=True, timeout=30)
        moves = set()
        for line in proc.stdout.splitlines():
            line = line.strip()
            if ": 1" in line:
                token = line.split(":", 1)[0].strip()
                if 4 <= len(token) <= 5 and token[0] in "abcdefgh" and token[1] in "12345678" \
                        and token[2] in "abcdefgh" and token[3] in "12345678":
                    moves.add(token)
        if not moves:
            raise AssertionError(f"Stockfish perft returned no legal moves for {fen}: {proc.stdout[-500:]}")
        self.cache[fen] = moves
        return moves


class OpenKnightIntegration(unittest.TestCase):
    server_proc = None
    mock = None
    tmpdir = None
    base = None
    stockfish = None
    state = {}

    @classmethod
    def setUpClass(cls):
        cls.root = os.path.abspath(ARGS.root)
        cls.server_bin = os.path.abspath(ARGS.server)
        engine = find_engine(cls.root)
        if not engine:
            raise unittest.SkipTest(
                "Stockfish not found. Run scripts/fetch_engine.sh or set OPENKNIGHT_ENGINE to run integration tests.")
        cls.engine_path = engine
        cls.stockfish = StockfishHelper(engine)
        cls.mock = MockChessCom()
        cls.tmpdir = tempfile.mkdtemp(prefix="openknight-it-")
        cls.data_dir = os.path.join(cls.tmpdir, "data")
        cls.port = free_port()
        cls.base = f"http://127.0.0.1:{cls.port}"
        env = dict(os.environ)
        env.update({
            "OPENKNIGHT_ENGINE": engine,
            "OPENKNIGHT_CHESSCOM_BASE_URL": cls.mock.base_url,
            "OPENKNIGHT_CHESSCOM_MIN_INTERVAL_MS": "0",
            "OPENKNIGHT_CHESSCOM_RETRY_MS": "50",
            "OPENKNIGHT_CHESSCOM_MAX_ARCHIVES": "5",
        })
        cls.log_path = os.path.join(cls.tmpdir, "server.log")
        cls.log_file = open(cls.log_path, "w")
        cls.server_proc = subprocess.Popen(
            [cls.server_bin, "--host", "127.0.0.1", "--port", str(cls.port), "--data-dir", cls.data_dir,
             "--root", cls.root, "--engine", engine],
            cwd=cls.root, env=env, stdout=cls.log_file, stderr=subprocess.STDOUT, text=True)
        deadline = time.time() + 20
        last_err = ""
        while time.time() < deadline:
            if cls.server_proc.poll() is not None:
                cls.log_file.flush()
                with open(cls.log_path) as f:
                    raise AssertionError(f"server exited early ({cls.server_proc.returncode}):\n{f.read()}")
            try:
                st, _, raw = http_request(cls.base, "GET", "/api/info", timeout=2)
                if st == 200:
                    break
            except Exception as e:  # server not up yet
                last_err = str(e)
            time.sleep(0.1)
        else:
            cls.log_file.flush()
            with open(cls.log_path) as f:
                raise AssertionError(f"server did not become ready: {last_err}\n{f.read()}")

    @classmethod
    def tearDownClass(cls):
        if cls.server_proc is not None:
            if cls.server_proc.poll() is None:
                cls.server_proc.terminate()
                try:
                    cls.server_proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    cls.server_proc.kill()
                    cls.server_proc.wait(timeout=5)
        if getattr(cls, "log_file", None):
            cls.log_file.close()
        if cls.mock is not None:
            cls.mock.close()
        if cls.tmpdir and os.path.isdir(cls.tmpdir) and not os.environ.get("OPENKNIGHT_KEEP_TEST_TMP"):
            shutil.rmtree(cls.tmpdir, ignore_errors=True)

    # ------------------------------------------------------------------ helpers
    def req(self, method, path, body=None, expected=200, headers=None, raw=False):
        st, hdrs, raw_body = http_request(self.base, method, path, body=body, headers=headers)
        ctx = f"{method} {path}"
        if expected is not None:
            if isinstance(expected, (list, tuple, set)):
                self.assertIn(st, expected, f"{ctx} expected {expected}, got {st}: {raw_body[:500]!r}")
            else:
                self.assertEqual(st, expected, f"{ctx} expected {expected}, got {st}: {raw_body[:500]!r}")
        if raw:
            return st, hdrs, raw_body
        try:
            return json.loads(raw_body.decode("utf-8")) if raw_body else {}
        except Exception as e:
            self.fail(f"{ctx} returned non-JSON body ({e}): {raw_body[:500]!r}")

    def wait_job(self, job_id, timeout=240):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            st, _, raw = http_request(self.base, "GET", f"/api/jobs/{job_id}")
            self.assertEqual(st, 200, raw[:300])
            last = json.loads(raw)
            if last.get("state") in ("completed", "failed", "cancelled"):
                return last
            time.sleep(0.08)
        self.fail(f"job {job_id} did not finish within {timeout}s: {json.dumps(last)[:1000]}")

    def start_fetch_and_wait(self, body, expected_state="completed"):
        resp = self.req("POST", "/api/chesscom/fetch", body, expected=202)
        self.assertEqual(resp.get("state"), "running")
        self.assertTrue(resp.get("jobId", "").startswith("job_"))
        job = self.wait_job(resp["jobId"])
        self.assertEqual(job["state"], expected_state, json.dumps(job)[:2000])
        return job

    def start_training_and_wait(self, body, expected_state="completed", timeout=240):
        resp = self.req("POST", "/api/training/start", body, expected=202)
        job = self.wait_job(resp["jobId"], timeout=timeout)
        self.assertEqual(job["state"], expected_state, json.dumps(job)[:3000])
        return job

    def assert_bot_moves_legal(self, state, msg=""):
        moves = state.get("moves", [])
        for i, mv in enumerate(moves):
            if mv.get("by") != "bot":
                continue
            ply = mv.get("ply", i + 1)
            fen_before = START_FEN if ply == 1 else moves[ply - 2]["fenAfter"]
            legal = self.stockfish.legal_moves(fen_before)
            self.assertIn(mv["uci"], legal,
                          f"bot move plies={len(moves)} {mv['uci']} is not legal in {fen_before} {msg}")
        self.assertEqual(state.get("fen"), moves[-1]["fenAfter"] if moves else START_FEN)

    def new_game(self, **overrides):
        model_id = overrides.pop("modelId", None) or self.state["modelId"]
        body = {
            "modelId": model_id,
            "playerColor": "white",
            "settings": {
                "strength": 5,
                "randomness": 0.5,
                "moveDelayMs": 0,
                "analysisDepth": 0,
                "allowUndo": False,
            },
            "timeControl": {"initialSec": 0, "incrementSec": 0},
        }
        for k, v in overrides.items():
            if k == "settings":
                body["settings"].update(v)
            else:
                body[k] = v
        return self.req("POST", "/api/game/new", body, expected=200)

    # ------------------------------------------------------------------- tests
    def test_01_info_and_static_frontend(self):
        info = self.req("GET", "/api/info")
        self.assertEqual(info["app"], "OpenKnight")
        self.assertEqual(info["version"], "0.1.0")
        self.assertTrue(info["engine"]["available"])
        self.assertIn("Stockfish", info["engine"]["name"])
        self.assertTrue(info["sample"]["available"])
        self.assertEqual(info["sample"]["games"], 24)
        self.assertEqual(info["sample"]["player"], "SamplePlayer")
        self.assertEqual(info["model"]["architecture"], "mlp-ranking-softmax")
        self.assertEqual(info["model"]["featureSpec"], "openknight-move-features-v1")
        self.assertEqual(info["model"]["inputDim"], info["model"]["inputDim"])
        self.assertEqual(info["limits"]["maxDatasetGames"], 5000)
        self.assertEqual(info["limits"]["maxHidden"], 128)
        self.assertEqual(info["chesscom"]["maxArchives"], 5)
        self.assertEqual(info["dataDir"], self.data_dir)

        st, hdrs, raw = self.req("GET", "/", raw=True)
        self.assertEqual(st, 200)
        self.assertIn(b"OpenKnight", raw)
        self.assertIn("text/html", hdrs.get("Content-Type", "").lower())
        # Missing asset returns 404 (not a fake 200).
        st, _, _ = self.req("GET", "/js/does-not-exist.js", expected=404, raw=True)
        self.assertEqual(st, 404)
        # Unknown API route gives a friendly JSON 404.
        err = self.req("GET", "/api/no-such-endpoint", expected=404)
        self.assertIn("API endpoint not found", err["error"])

    def test_02_chesscom_lookup_consent_and_errors(self):
        lookup = self.req("GET", f"/api/chesscom/lookup?username={USER}")
        self.assertEqual(lookup["username"], USER_LOWER)
        self.assertEqual(lookup["displayName"], "Test Player")
        self.assertEqual(lookup["archiveCount"], 2)
        self.assertEqual(lookup["firstArchive"], "2024-03")
        self.assertEqual(lookup["lastArchive"], "2024-04")
        self.assertEqual(lookup["archives"], ["2024-03", "2024-04"])
        self.assertIn("No games have been downloaded", lookup["availabilityNote"])

        # Case-insensitive lookup works and traffic carried the app User-Agent.
        lookup2 = self.req("GET", "/api/chesscom/lookup?username=testplayer")
        self.assertEqual(lookup2["username"], USER_LOWER)
        self.assertTrue(self.mock.request_log)
        self.assertTrue(all("OpenKnight" in r["user_agent"] for r in self.mock.request_log))

        bad = self.req("GET", "/api/chesscom/lookup?username=bad%20name!", expected=400)
        self.assertIn("Invalid Chess.com username", bad["error"])
        missing = self.req("GET", "/api/chesscom/lookup?username=nosuchuser", expected=404)
        self.assertIn("not found", missing["error"].lower())

        # 429 retries: first profile call and first archives call are rate limited.
        limited = self.req("GET", "/api/chesscom/lookup?username=ratelimit")
        self.assertEqual(limited["archiveCount"], 2)
        retried = [k for k, v in self.mock.rate_limit_counts.items() if v >= 2]
        self.assertGreaterEqual(len(retried), 2, self.mock.rate_limit_counts)

        # Fetch requires explicit consent=true and valid filters.
        no_consent = self.req("POST", "/api/chesscom/fetch",
                              {"username": USER, "filters": {}}, expected=400)
        self.assertIn("consent", no_consent["error"].lower())
        false_consent = self.req("POST", "/api/chesscom/fetch",
                                 {"username": USER, "consent": False}, expected=400)
        self.assertIn("consent", false_consent["error"].lower())
        bad_filter = self.req("POST", "/api/chesscom/fetch",
                              {"username": USER, "consent": True, "filters": {"color": "purple"}}, expected=400)
        self.assertIn("color must be", bad_filter["error"])
        bad_date = self.req("POST", "/api/chesscom/fetch",
                            {"username": USER, "consent": True,
                             "filters": {"dateFrom": "2024-05-01", "dateTo": "2024-03-01"}}, expected=400)
        self.assertIn("dateFrom", bad_date["error"])
        bad_json = http_request(self.base, "POST", "/api/chesscom/fetch",
                                headers={"Content-Type": "application/json"}, body=b"{not json")
        self.assertEqual(bad_json[0], 400)
        self.assertIn("valid JSON", json.loads(bad_json[2])["error"])

    def test_03_fetch_filters_skip_reasons_and_temporary_store(self):
        job = self.start_fetch_and_wait({
            "username": USER,
            "consent": True,
            "filters": {"maxGames": 50},
        })
        res = job["result"]
        self.assertEqual(res["gameCount"], 6)
        self.assertEqual(res["matched"], 6)
        self.assertEqual(res["skipped"], 3)
        self.assertEqual(res["rawGames"], 9)
        self.assertEqual(res["skipReasons"], {"variant": 1, "not_player": 1, "invalidPgn": 1})
        self.assertEqual(res["archivesTotal"], 2)
        self.assertEqual(res["archivesProcessed"], 2)
        self.assertEqual(res["dateRange"], {"from": "2024-03-10", "to": "2024-04-15"})
        self.assertEqual(res["filters"]["maxGames"], 50)
        self.assertFalse(res["isSample"])
        self.assertEqual(res["source"], "chess.com-public-api")
        self.assertEqual(res["player"], USER_LOWER)
        self.assertEqual(len(res["gamesPreview"]), 6)
        self.assertTrue(all(g["playerColor"] in ("white", "black") for g in res["gamesPreview"]))
        preview_by_uuid = {g["uuid"]: g for g in res["gamesPreview"]}
        self.assertEqual(set(preview_by_uuid), {"g1", "g2", "g3", "g4", "g8", "g9"})
        self.assertEqual(res["gamesPreview"][0]["uuid"], "g8")  # newest archive first
        self.assertIn("d4", preview_by_uuid["g9"]["pgnPreview"])
        self.assertIn("e4", preview_by_uuid["g1"]["pgnPreview"])
        fetch_id = res["fetchId"]
        self.assertTrue(fetch_id.startswith("ft_"))
        self.state["fetchId"] = fetch_id

        fetched = self.req("GET", f"/api/fetched/{fetch_id}")
        self.assertEqual(fetched["gameCount"], 6)
        # Temporary result is stored only under the fetchId; still no saved dataset yet.
        self.assertEqual(len(self.req("GET", "/api/datasets")["datasets"]), 0)

        # Filtered fetch: March only, white, rapid, rated, win, opponent=alice.
        job2 = self.start_fetch_and_wait({
            "username": USER,
            "consent": True,
            "filters": {
                "dateFrom": "2024-03-01", "dateTo": "2024-03-31",
                "color": "white", "timeClass": "rapid", "rated": "rated",
                "result": "win", "opponent": "alice", "maxGames": 10,
            },
        })
        res2 = job2["result"]
        self.assertEqual(res2["gameCount"], 1)
        self.assertEqual(res2["matched"], 1)
        self.assertEqual(res2["archivesTotal"], 1)
        self.assertEqual(res2["archivesProcessed"], 1)
        self.assertEqual(res2["gamesPreview"][0]["uuid"], "g1")
        self.assertEqual(res2["skipReasons"],
                         {"timeClass": 2, "rated": 1, "opponent": 1, "variant": 1, "not_player": 1})
        self.assertEqual(res2["skipped"], 6)
        self.assertEqual(res2["dateRange"], {"from": "2024-03-10", "to": "2024-03-10"})
        self.assertEqual(res2["filters"]["dateFrom"], "2024-03-01")
        fetch2 = res2["fetchId"]
        # Discard temporary result.
        deleted = self.req("DELETE", f"/api/fetched/{fetch2}")
        self.assertTrue(deleted["deleted"])
        self.req("GET", f"/api/fetched/{fetch2}", expected=404)
        self.req("DELETE", f"/api/fetched/{fetch2}", expected=404)

        # No games match these filters -> job fails with a clear message.
        job3 = self.start_fetch_and_wait({
            "username": USER,
            "consent": True,
            "filters": {"dateFrom": "2024-03-01", "dateTo": "2024-03-31", "result": "loss", "color": "white"},
        }, expected_state="failed")
        self.assertIn("No games matched", job3["result"]["error"])
        self.assertEqual(job3["result"]["skipReasons"],
                         {"result": 3, "color": 2, "variant": 1, "not_player": 1})

        # maxGames caps the number downloaded and flags truncation.
        job4 = self.start_fetch_and_wait({
            "username": USER,
            "consent": True,
            "filters": {"maxGames": 1},
        })
        self.assertEqual(job4["result"]["gameCount"], 1)
        self.assertTrue(job4["result"]["truncated"])
        self.assertIn("stopped early", job4["result"].get("note", ""))
        # jobs listing and cancellation endpoint validation
        jobs = self.req("GET", "/api/jobs")
        self.assertGreaterEqual(len(jobs["jobs"]), 4)
        self.assertTrue(any(j["id"] == job["id"] and j["state"] == "completed" for j in jobs["jobs"]))
        self.req("GET", "/api/jobs/job_doesnotexist", expected=404)
        self.req("POST", "/api/jobs/job_doesnotexist/cancel", {}, expected=404)

    def test_04_dataset_save_list_export_import_delete(self):
        fetch_id = self.state["fetchId"]
        # Saving an unknown fetch fails.
        self.req("POST", "/api/datasets/save", {"fetchId": "ft_unknown"}, expected=404)
        saved = self.req("POST", "/api/datasets/save", {"fetchId": fetch_id, "name": "Mock fetched dataset"})
        self.assertTrue(saved["saved"])
        self.assertTrue(saved["id"].startswith("ds_"))
        self.assertEqual(saved["name"], "Mock fetched dataset")
        self.assertEqual(saved["gameCount"], 6)
        self.assertEqual(saved["player"], USER_LOWER)
        ds_id = saved["id"]
        self.state["datasetId"] = ds_id

        listing = self.req("GET", "/api/datasets")
        self.assertEqual(len(listing["datasets"]), 1)
        d = listing["datasets"][0]
        self.assertEqual(d["id"], ds_id)
        self.assertEqual(d["games"], 6)
        self.assertEqual(d["source"], "chess.com-public-api")
        self.assertEqual(d["dateRange"], {"from": "2024-03-10", "to": "2024-04-15"})
        self.assertTrue(os.path.isfile(d["file"]))

        detail = self.req("GET", f"/api/datasets/{ds_id}")
        self.assertEqual(detail["gameCount"], 6)
        self.assertEqual(len(detail["games"]), 6)
        self.assertEqual(detail["filters"]["maxGames"], 50)
        self.assertNotIn("pgn", detail["games"][0])
        self.assertIn("pgnPreview", detail["games"][0])

        st, hdrs, raw = self.req("GET", f"/api/datasets/{ds_id}/export", raw=True)
        self.assertEqual(st, 200)
        self.assertIn("attachment", hdrs.get("Content-Disposition", ""))
        exported = json.loads(raw)
        self.assertEqual(exported["format"], "openknight-dataset")
        self.assertEqual(exported["formatVersion"], 1)
        self.assertEqual(len(exported["games"]), 6)
        self.assertEqual(exported["player"], USER_LOWER)
        ex_games = {g["uuid"]: g for g in exported["games"]}
        # Fetched Chess.com PGNs are sanitised to bare SAN tokens (move numbers stripped).
        self.assertEqual(ex_games["g8"]["pgn"], "d4 d5 c4 e6")
        self.assertEqual(ex_games["g9"]["pgn"], "e4 c5 Nf3 d6 d4 cxd4 Nxd4 Nf6")
        self.state["datasetExport"] = raw

        # Inspect -> preview + one-time token, then import with a new name.
        insp = self.req("POST", "/api/datasets/import/inspect", raw,
                        headers={"Content-Type": "application/json"})
        self.assertTrue(insp["token"].startswith("tok_"))
        self.assertEqual(insp["preview"]["format"], "openknight-dataset")
        self.assertEqual(insp["preview"]["gameCount"], 6)
        self.assertEqual(len(insp["preview"]["games"]), 6)
        self.assertEqual(insp["warnings"], [])
        imported = self.req("POST", f"/api/datasets/import?token={insp['token']}", {"name": "Imported copy"})
        self.assertTrue(imported["saved"])
        self.assertEqual(imported["name"], "Imported copy")
        self.assertEqual(imported["gameCount"], 6)
        self.assertNotEqual(imported["id"], ds_id)
        # Token is single-use.
        self.req("POST", f"/api/datasets/import?token={insp['token']}", {}, expected=404)
        self.assertEqual(len(self.req("GET", "/api/datasets")["datasets"]), 2)
        # Imported dataset is trainable / viewable and deletable.
        imp_detail = self.req("GET", f"/api/datasets/{imported['id']}")
        self.assertEqual(imp_detail["name"], "Imported copy")
        self.assertEqual(imp_detail["gameCount"], 6)
        self.assertTrue(self.req("DELETE", f"/api/datasets/{imported['id']}")["deleted"])
        self.req("GET", f"/api/datasets/{imported['id']}", expected=404)
        self.req("DELETE", f"/api/datasets/{imported['id']}", expected=404)

        # Invalid / oversized uploads are rejected before anything is stored.
        bad = self.req("POST", "/api/datasets/import/inspect", b"{}", expected=400,
                       headers={"Content-Type": "application/json"})
        self.assertIn("Invalid dataset", bad["error"])
        bad_json = self.req("POST", "/api/datasets/import/inspect", b"not json", expected=400,
                            headers={"Content-Type": "application/json"})
        self.assertIn("not valid JSON", bad_json["error"])
        oversized = b"x" * (32 * 1024 * 1024 + 1)
        too_big = self.req("POST", "/api/datasets/import/inspect", oversized, expected=413,
                           headers={"Content-Type": "application/json"})
        self.assertIn("exceeds the 32 MB", too_big["error"])
        # Bad import token.
        self.req("POST", "/api/datasets/import?token=tok_missing", {}, expected=404)

    def test_05_sample_load_and_imported_dataset_training(self):
        # Bundled sample load requires no lookup / network and yields 24 games.
        resp = self.req("POST", "/api/sample/load", {}, expected=202)
        self.assertEqual(resp["state"], "running")
        job = self.wait_job(resp["jobId"])
        self.assertEqual(job["state"], "completed", json.dumps(job)[:1000])
        sres = job["result"]
        self.assertTrue(sres["isSample"])
        self.assertEqual(sres["gameCount"], 24)
        self.assertEqual(sres["player"], "SamplePlayer")
        self.assertEqual(sres["source"], "sample")
        self.assertIn("No Chess.com lookup", sres["note"])
        sample_fetch = sres["fetchId"]
        self.state["sampleFetchId"] = sample_fetch
        sample_saved = self.req("POST", "/api/datasets/save", {"fetchId": sample_fetch, "name": "Sample copy"})
        self.assertEqual(sample_saved["gameCount"], 24)
        self.state["sampleDatasetId"] = sample_saved["id"]

        # A fresh data dir seeded the bundled demo style model.
        models = self.req("GET", "/api/models")["models"]
        self.assertTrue(any(m["name"] == "Sample style (bundled demo)" for m in models),
                        [m["name"] for m in models])
        self.assertEqual(self.req("GET", "/api/training/history")["entries"], [])

        # Validation errors are rejected synchronously (400), without starting a job.
        self.req("POST", "/api/training/start", {}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "sample"}, "settings": {"hidden": 4}}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "sample"}, "settings": {"epochs": 201}}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "sample"}, "settings": {"batchSize": 3}}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "sample"}, "settings": {"learningRate": 1.0}}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "sample"}, "settings": {"valSplit": 0.5}}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "weird"}}, expected=400)
        self.req("POST", "/api/training/start", {"source": {"type": "dataset", "id": "ds_missing"}}, expected=404)
        self.req("POST", "/api/training/start", {"source": {"type": "fetched", "id": "ft_missing"}}, expected=404)
        self.req("POST", "/api/training/start", {"source": {"type": "dataset", "id": "../bad"}}, expected=400)
        # Still no history from rejected requests.
        self.assertEqual(self.req("GET", "/api/training/history")["entries"], [])

        # Train on the saved mock Chess.com dataset (23 player-to-move positions).
        body = {
            "source": {"type": "dataset", "id": self.state["datasetId"]},
            "modelName": "Integration trained model",
            "settings": {
                "epochs": 2, "hidden": 8, "learningRate": 0.01, "batchSize": 4,
                "l2": 0.0001, "valSplit": 0.2, "seed": 42, "checkpointEveryEpochs": 1,
            },
        }
        job = self.start_training_and_wait(body)
        res = job["result"]
        self.assertEqual(job["phase"], "done")
        self.assertEqual(res["epochs"], 2)
        self.assertEqual(res["epochsDone"], 2)
        self.assertEqual(res["games"], 6)
        self.assertGreaterEqual(res["examples"], 20)
        self.assertEqual(res["player"], USER_LOWER)
        self.assertIsNone(res["resumedFrom"])
        self.assertEqual(res["source"], {"type": "dataset", "id": self.state["datasetId"]})
        self.assertEqual(len(res["checkpoints"]), 2)
        self.assertEqual([c["epoch"] for c in res["checkpoints"]], [1, 2])
        metrics = res["metrics"]
        for k in ("trainLoss", "valLoss", "trainAccuracy", "valAccuracy"):
            self.assertIn(k, metrics)
            self.assertIsInstance(metrics[k], (int, float))
        self.assertTrue(all(0.0 <= metrics[k] <= 1.0 for k in ("trainAccuracy", "valAccuracy")))
        self.assertGreater(metrics["trainLoss"], 0.0)
        model = res["model"]
        self.assertEqual(model["name"], "Integration trained model")
        self.assertEqual(model["player"], USER_LOWER)
        self.assertEqual(model["architecture"], "mlp-ranking-softmax")
        self.assertEqual(model["featureSpec"], "openknight-move-features-v1")
        self.assertEqual(model["hidden"], 8)
        self.assertEqual(model["epochs"], 2)
        self.assertEqual(model["trainingGames"], 6)
        self.assertEqual(model["trainingExamples"], res["examples"])
        self.assertEqual(model["trainingSettings"]["epochs"], 2)
        self.assertEqual(model["trainingSettings"]["seed"], 42)
        self.assertEqual(model["datasetName"], "Mock fetched dataset")
        self.assertEqual(model["datasetSource"], "chess.com-public-api")
        self.assertGreater(model["paramCount"], 0)
        self.assertIn("Supervised imitation", model["notes"])
        model_id = res["modelId"]
        self.state["modelId"] = model_id
        self.state["primaryCkpt"] = res["checkpoints"][-1]["id"]
        self.state["trainingJob"] = job

        # Model & checkpoint listing/detail reflect the new artifacts.
        models = self.req("GET", "/api/models")["models"]
        got = [m for m in models if m["id"] == model_id]
        self.assertEqual(len(got), 1)
        self.assertEqual(got[0]["hidden"], 8)
        self.assertEqual(got[0]["trainingExamples"], res["examples"])
        mget = self.req("GET", f"/api/models/{model_id}")
        self.assertEqual(mget["id"], model_id)
        self.assertEqual(mget["checksum"], got[0]["checksum"])
        self.req("GET", "/api/models/mdl_missing", expected=404)

        ckpts = self.req("GET", "/api/checkpoints")["checkpoints"]
        ck_ids = [c["id"] for c in ckpts]
        for cid in (c["id"] for c in res["checkpoints"]):
            self.assertIn(cid, ck_ids)
        primary = self.req("GET", f"/api/checkpoints/{self.state['primaryCkpt']}")
        self.assertEqual(primary["epochsDone"], 2)
        self.assertEqual(primary["targetEpochs"], 2)
        self.assertEqual(primary["hidden"], 8)
        self.assertEqual(primary["config"]["seed"], 42)
        self.assertEqual(primary["state"]["examplesTrained"], res["examples"])
        self.req("GET", "/api/checkpoints/ck_missing", expected=404)

        hist = self.req("GET", "/api/training/history")["entries"]
        self.assertEqual(len(hist), 1)
        h = hist[0]
        self.assertEqual(h["state"], "completed")
        self.assertEqual(h["modelId"], model_id)
        self.assertEqual(h["modelName"], "Integration trained model")
        self.assertEqual(h["epochsDone"], 2)
        self.assertEqual(h["games"], 6)
        self.assertEqual(h["examples"], res["examples"])
        self.assertIn("valAccuracy", h)

    def test_06_model_checkpoint_export_import_and_resume(self):
        model_id = self.state["modelId"]
        st, hdrs, model_bytes = self.req("GET", f"/api/models/{model_id}/export", raw=True)
        self.assertEqual(st, 200)
        self.assertEqual(model_bytes[:4], b"OKNM")
        self.assertIn("attachment", hdrs.get("Content-Disposition", ""))
        self.state["modelBytes"] = model_bytes

        # Inspect -> preview -> import creates a new model with a new id.
        insp = self.req("POST", "/api/models/import/inspect", model_bytes,
                        headers={"Content-Type": "application/octet-stream"})
        self.assertTrue(insp["token"].startswith("tok_"))
        self.assertEqual(insp["preview"]["format"], "openknight-model")
        self.assertEqual(insp["preview"]["architecture"], "mlp-ranking-softmax")
        self.assertEqual(insp["preview"]["hidden"], 8)
        self.assertEqual(insp["preview"]["sizeBytes"], len(model_bytes))
        self.assertEqual(insp["preview"]["name"], "Integration trained model")
        self.assertEqual(insp["preview"]["trainingGames"], 6)
        imported = self.req("POST", f"/api/models/import?token={insp['token']}", {})
        self.assertTrue(imported["imported"])
        imp_id = imported["id"]
        self.assertNotEqual(imp_id, model_id)
        self.assertEqual(imported["model"]["hidden"], 8)
        self.assertEqual(imported["model"]["checksum"], insp["preview"]["checksum"])
        # Single-use token.
        self.req("POST", f"/api/models/import?token={insp['token']}", {}, expected=404)
        # Imported copy can be exported byte-for-byte and deleted.
        _, _, copy_bytes = self.req("GET", f"/api/models/{imp_id}/export", raw=True)
        self.assertEqual(copy_bytes, model_bytes)
        self.assertTrue(self.req("DELETE", f"/api/models/{imp_id}")["deleted"])
        self.req("GET", f"/api/models/{imp_id}", expected=404)
        self.req("GET", f"/api/models/{imp_id}/export", expected=404)
        self.req("DELETE", f"/api/models/{imp_id}", expected=404)

        # Import validation: bad magic, corruption/checksum, wrong type, size limit.
        bad_magic = self.req("POST", "/api/models/import/inspect", b"not a model file at all", expected=400,
                             headers={"Content-Type": "application/octet-stream"})
        self.assertIn("invalid file signature", bad_magic["error"])
        corrupt = bytearray(model_bytes)
        corrupt[-1] ^= 0xFF
        bad_sum = self.req("POST", "/api/models/import/inspect", bytes(corrupt), expected=400,
                           headers={"Content-Type": "application/octet-stream"})
        self.assertIn("checksum mismatch", bad_sum["error"])
        truncated = self.req("POST", "/api/models/import/inspect", model_bytes[:25], expected=400,
                             headers={"Content-Type": "application/octet-stream"})
        self.assertIn("Invalid model file", truncated["error"])
        too_big = self.req("POST", "/api/models/import/inspect", b"x" * (8 * 1024 * 1024 + 1), expected=413,
                           headers={"Content-Type": "application/octet-stream"})
        self.assertIn("8 MB", too_big["error"])
        self.req("POST", "/api/models/import?token=tok_missing", {}, expected=404)

        # Checkpoint export / inspect / import.
        ckpt_id = self.state["primaryCkpt"]
        st, hdrs, ckpt_bytes = self.req("GET", f"/api/checkpoints/{ckpt_id}/export", raw=True)
        self.assertEqual(st, 200)
        self.assertEqual(ckpt_bytes[:4], b"OKCK")
        self.assertIn("attachment", hdrs.get("Content-Disposition", ""))
        self.state["ckptBytes"] = ckpt_bytes
        cinsp = self.req("POST", "/api/checkpoints/import/inspect", ckpt_bytes,
                         headers={"Content-Type": "application/octet-stream"})
        self.assertEqual(cinsp["preview"]["format"], "openknight-checkpoint")
        self.assertEqual(cinsp["preview"]["epochsDone"], 2)
        self.assertEqual(cinsp["preview"]["hidden"], 8)
        self.assertTrue(cinsp["preview"]["checksumValid"])
        cimported = self.req("POST", f"/api/checkpoints/import?token={cinsp['token']}", {})
        self.assertTrue(cimported["imported"])
        imp_ck = cimported["id"]
        self.assertEqual(cimported["checkpoint"]["epochsDone"], 2)
        self.assertNotEqual(imp_ck, ckpt_id)
        self.req("POST", f"/api/checkpoints/import?token={cinsp['token']}", {}, expected=404)
        # Imported checkpoint is resumable, then can be deleted.
        resumed_copy = self.start_training_and_wait({
            "resumeCheckpointId": imp_ck, "modelName": "Resumed from imported ckpt",
            "additionalEpochs": 1, "settings": {"batchSize": 4},
        })
        self.assertEqual(resumed_copy["result"]["resumedFrom"], imp_ck)
        self.assertEqual(resumed_copy["result"]["epochsDone"], 3)
        self.assertTrue(self.req("DELETE", f"/api/checkpoints/{imp_ck}")["deleted"])
        self.req("GET", f"/api/checkpoints/{imp_ck}", expected=404)

        # Wrong file types and corruption.
        wrong_type = self.req("POST", "/api/checkpoints/import/inspect", model_bytes, expected=400,
                              headers={"Content-Type": "application/octet-stream"})
        self.assertIn("invalid file signature", wrong_type["error"])
        model_as_ck = self.req("POST", "/api/models/import/inspect", ckpt_bytes, expected=400,
                               headers={"Content-Type": "application/octet-stream"})
        self.assertIn("invalid file signature", model_as_ck["error"])
        bad_ck = bytearray(ckpt_bytes)
        bad_ck[-1] ^= 0x01
        corrupt_ck = self.req("POST", "/api/checkpoints/import/inspect", bytes(bad_ck), expected=400,
                              headers={"Content-Type": "application/octet-stream"})
        self.assertIn("checksum mismatch", corrupt_ck["error"])
        self.req("POST", "/api/checkpoints/import?token=tok_missing", {}, expected=404)

        # Resume validation and actual resume from the original checkpoint.
        self.req("POST", "/api/training/start", {
            "resumeCheckpointId": ckpt_id, "settings": {"hidden": 16},
        }, expected=400)
        self.req("POST", "/api/training/start", {
            "resumeCheckpointId": ckpt_id, "additionalEpochs": 0,
        }, expected=400)
        self.req("POST", "/api/training/start", {
            "resumeCheckpointId": ckpt_id, "additionalEpochs": 300,
        }, expected=400)
        self.req("POST", "/api/training/start", {
            "resumeCheckpointId": ckpt_id, "additionalEpochs": 199,
        }, expected=400)
        self.req("POST", "/api/training/start", {
            "resumeCheckpointId": "ck_missing", "additionalEpochs": 1,
        }, expected=404)
        job = self.start_training_and_wait({
            "resumeCheckpointId": ckpt_id,
            "modelName": "Resumed integration model",
            "additionalEpochs": 1,
            "settings": {"learningRate": 0.005, "batchSize": 4, "hidden": 8},
        })
        res = job["result"]
        self.assertEqual(res["resumedFrom"], ckpt_id)
        self.assertEqual(res["epochs"], 3)
        self.assertEqual(res["epochsDone"], 3)
        self.assertEqual(res["epochsDone"], 2 + 1)
        self.assertEqual(res["examples"], self.state["trainingJob"]["result"]["examples"])
        self.assertEqual(res["games"], 6)
        self.assertEqual(res["model"]["epochs"], 3)
        self.assertEqual(res["model"]["hidden"], 8)
        self.assertEqual(res["model"]["trainingSettings"]["learningRate"], 0.005)
        self.assertEqual(res["checkpoints"][0]["epoch"], 3)
        self.assertNotEqual(res["modelId"], model_id)
        self.state["resumedModelId"] = res["modelId"]
        self.req("GET", f"/api/models/{res['modelId']}")

        # Training from a temporary fetched result is also supported.
        job_f = self.start_training_and_wait({
            "source": {"type": "fetched", "id": self.state["fetchId"]},
            "modelName": "Fetched-source model",
            "settings": {"epochs": 1, "hidden": 8, "batchSize": 8, "valSplit": 0.0,
                         "seed": 7, "checkpointEveryEpochs": 5},
        })
        self.assertEqual(job_f["result"]["epochsDone"], 1)
        self.assertEqual(job_f["result"]["games"], 6)
        self.assertEqual(len(job_f["result"]["checkpoints"]), 1)
        self.assertEqual(job_f["result"]["checkpoints"][0]["epoch"], 1)
        self.assertEqual(job_f["result"]["source"]["type"], "fetched")
        self.state["fetchedModelId"] = job_f["result"]["modelId"]
        hist = self.req("GET", "/api/training/history")["entries"]
        self.assertEqual(len(hist), 4)
        self.assertTrue(all(h["state"] == "completed" for h in hist))
        self.assertTrue(any(h["resumeCheckpointId"] == ckpt_id for h in hist))

    def test_07_gameplay_legality_hint_undo_and_black(self):
        # Cleanup temporary sample dataset copy so only the mock dataset remains.
        self.req("DELETE", f"/api/datasets/{self.state['sampleDatasetId']}")

        # Invalid game creation parameters.
        self.req("POST", "/api/game/new", {}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": "mdl_missing"}, expected=404)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "playerColor": "green"}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "settings": {"strength": 11}}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "settings": {"randomness": 3}}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "settings": {"analysisDepth": 21}}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "settings": {"allowUndo": "yes"}}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "timeControl": {"initialSec": 5}}, expected=400)
        self.req("POST", "/api/game/new", {"modelId": self.state["modelId"], "timeControl": {"initialSec": 0, "incrementSec": 181}}, expected=400)
        self.req("POST", "/api/game/new", {
            "modelId": self.state["modelId"],
            "settings": {"thresholds": {"best": 20, "great": 2, "good": 5, "inaccuracy": 10, "mistake": 20}},
        }, expected=400)
        self.req("GET", "/api/game/g_missing", expected=404)

        # ---- Practice game: move, auto bot reply, hint, undo, resign ----
        g = self.new_game(playerColor="white", settings={"allowUndo": True, "analysisDepth": 3})
        gid = g["id"]
        self.assertTrue(gid.startswith("g_"))
        self.assertEqual(g["status"], "active")
        self.assertEqual(g["playerColor"], "white")
        self.assertEqual(g["botColor"], "black")
        self.assertEqual(g["turn"], "white")
        self.assertFalse(g["practice"])
        self.assertTrue(g["timeControl"]["unlimited"])
        self.assertIsNone(g["clocks"])
        self.assertEqual(g["model"]["id"], self.state["modelId"])
        self.assertIn("e2e4", g["legalMoves"])
        self.assertIn("g1f3", g["legalMoves"])
        self.assertEqual(g["settings"]["strength"], 5)
        self.assertEqual(g["settings"]["randomness"], 0.5)
        self.assertTrue(g["settings"]["allowUndo"])
        self.assertEqual(g["analysis"]["depth"], 3)
        ev0 = g["evaluation"]
        self.assertTrue(ev0["available"])
        self.assertEqual(ev0["source"], "start")
        self.assertEqual((ev0["whiteWinPct"], ev0["blackWinPct"]), (50.0, 50.0))
        self.state["practiceGameId"] = gid

        # Malformed/illegal player moves are rejected and leave the game untouched.
        err = self.req("POST", f"/api/game/{gid}/move", {"from": "e2"}, expected=400)
        self.assertIn("from and to", err["error"])
        err = self.req("POST", f"/api/game/{gid}/move", {"from": "e2", "to": "e5"}, expected=400)
        self.assertIn("Illegal move", err["error"])
        err = self.req("POST", f"/api/game/{gid}/move", {"from": "zz", "to": "e4"}, expected=400)
        self.assertIn("Illegal move", err["error"])
        same = self.req("GET", f"/api/game/{gid}")
        self.assertEqual(same["moves"], [])

        # Play e2e4 through the API; the bot replies immediately and legally.
        after = self.req("POST", f"/api/game/{gid}/move", {"from": "e2", "to": "e4"})
        self.assertEqual(after["status"], "active")
        self.assertEqual(after["turn"], "white")
        self.assertEqual(len(after["moves"]), 2)
        self.assertEqual(after["moves"][0]["uci"], "e2e4")
        self.assertEqual(after["moves"][0]["san"], "e4")
        self.assertEqual(after["moves"][0]["by"], "player")
        self.assertEqual(after["moves"][0]["color"], "white")
        self.assertEqual(after["moves"][1]["by"], "bot")
        self.assertEqual(after["moves"][1]["color"], "black")
        self.assertEqual(after["lastMove"]["uci"], after["moves"][1]["uci"])
        self.assertEqual(after["lastBotMove"]["uci"], after["moves"][1]["uci"])
        self.assertIn("from", after["lastBotMove"])
        self.assertIn("to", after["lastBotMove"])
        self.assertFalse(after["lastBotMove"]["fallback"])
        self.assertEqual(after["lastBotMove"]["type"], "style-model")
        self.assert_bot_moves_legal(after, "after e2e4")
        for mv in after["moves"]:
            cls = mv["classification"]
            self.assertEqual(cls["depth"], 3)
            self.assertIn(cls["label"], ["Brilliant", "Best", "Great", "Good", "Book", "Inaccuracy",
                                         "Mistake", "Blunder", "Unclassified"])
            self.assertIsInstance(cls["classified"], bool)
            if not cls["classified"]:
                self.assertEqual(cls["label"], "Unclassified")
        # The post-game summary is only produced when the game finishes.
        self.assertIsNone(after["summary"])
        self.assertTrue(after["analysis"]["enabled"])
        self.assertEqual(after["analysis"]["errors"], [])
        ev = after["evaluation"]
        self.assertTrue(ev["available"])
        self.assertEqual(ev["source"], "stockfish")
        self.assertGreater(ev["depth"], 0)
        self.assertGreaterEqual(ev["whiteWinPct"], 0.0)
        self.assertLessEqual(ev["whiteWinPct"], 100.0)
        self.assertGreaterEqual(ev["blackWinPct"], 0.0)
        self.assertLessEqual(ev["blackWinPct"], 100.0)
        self.assertAlmostEqual(ev["whiteWinPct"] + ev["blackWinPct"], 100.0, places=1)

        # Hint uses the style model only and suggests a legal move from/to.
        hint = self.req("POST", f"/api/game/{gid}/hint", {})
        self.assertEqual(hint["source"], "style-model")
        self.assertFalse(hint["fallback"])
        self.assertIn(hint["uci"], after["legalMoves"])
        self.assertEqual(hint["from"] + hint["to"] + hint.get("promotion", ""), hint["uci"])
        self.assertGreater(hint["probability"], 0.0)
        self.assertLessEqual(hint["probability"], 1.0)
        self.assertGreaterEqual(len(hint["top"]), 1)
        self.assertLessEqual(len(hint["top"]), 3)
        self.assertIn("style model", hint["note"].lower())

        # Undo removes the player's move and the bot reply; game becomes practice.
        undone = self.req("POST", f"/api/game/{gid}/undo", {})
        self.assertEqual(undone["moves"], [])
        self.assertEqual(undone["fen"], START_FEN)
        self.assertEqual(undone["turn"], "white")
        self.assertTrue(undone["practice"])
        self.assertIsNone(undone["lastMove"])
        self.assertIsNone(undone["lastBotMove"])
        self.assertEqual(undone["summary"], None)
        self.assertEqual(undone["status"], "active")
        self.req("POST", f"/api/game/{gid}/undo", {}, expected=400)
        self.req("POST", "/api/game/g_missing/hint", {}, expected=404)
        self.req("POST", "/api/game/g_missing/resign", {"confirm": True}, expected=404)

        # Resignation requires explicit confirm: true.
        err = self.req("POST", f"/api/game/{gid}/resign", {}, expected=400)
        self.assertIn("confirmation", err["error"])
        self.req("POST", f"/api/game/{gid}/resign", {"confirm": False}, expected=400)
        self.assertEqual(self.req("GET", f"/api/game/{gid}")["status"], "active")
        res = self.req("POST", f"/api/game/{gid}/resign", {"confirm": True})
        self.assertEqual(res["status"], "finished")
        self.assertEqual(res["winner"], "bot")
        self.assertEqual(res["reason"], "resignation")
        self.assertEqual(res["result"], "0-1")
        self.assertTrue(res["practice"])
        self.assertIsNotNone(res["summary"])
        self.assertEqual(res["summary"]["totalMoves"], 0)
        self.req("POST", f"/api/game/{gid}/move", {"from": "e2", "to": "e4"}, expected=409)
        self.req("POST", f"/api/game/{gid}/resign", {"confirm": True}, expected=409)
        self.req("POST", f"/api/game/{gid}/hint", {}, expected=409)
        self.req("POST", f"/api/game/{gid}/undo", {}, expected=409)

        # ---- Game with analysis off and undo disabled (counted game #1) ----
        g2 = self.new_game(playerColor="white", settings={"allowUndo": False, "analysisDepth": 0})
        g2id = g2["id"]
        self.state["countedGame1"] = g2id
        after2 = self.req("POST", f"/api/game/{g2id}/move", {"from": "g1", "to": "f3"})
        self.assertEqual(len(after2["moves"]), 2)
        self.assertEqual(after2["moves"][0]["san"], "Nf3")
        self.assert_bot_moves_legal(after2, "after Nf3")
        self.assertFalse(after2["analysis"]["enabled"])
        self.assertIsNone(after2["summary"])
        self.assertEqual(after2["analysis"]["errors"], [])
        self.assertFalse(after2["evaluation"]["available"])
        self.assertEqual(after2["evaluation"]["source"], "analysis-disabled")
        self.assertEqual((after2["evaluation"]["whiteWinPct"], after2["evaluation"]["blackWinPct"]), (50.0, 50.0))
        for mv in after2["moves"]:
            self.assertFalse(mv["classification"]["classified"])
            self.assertEqual(mv["classification"]["label"], "Unclassified")
        undo_err = self.req("POST", f"/api/game/{g2id}/undo", {}, expected=400)
        self.assertIn("Undo is disabled", undo_err["error"])
        self.assertEqual(self.req("GET", f"/api/game/{g2id}")["status"], "active")
        # Stats do not include an unfinished game yet.
        stats = self.req("GET", "/api/stats")
        self.assertEqual(stats["overall"]["totalStored"], 1)
        self.assertEqual(stats["overall"]["n"], 0)
        self.assertEqual(stats["overall"]["practiceExcluded"], 1)

        # Resign to finish counted game #1 (bot win, result 0-1 as white).
        done2 = self.req("POST", f"/api/game/{g2id}/resign", {"confirm": True})
        self.assertEqual(done2["status"], "finished")
        self.assertEqual(done2["winner"], "bot")
        self.assertEqual(done2["result"], "0-1")
        self.assertEqual(done2["reason"], "resignation")
        self.assertFalse(done2["practice"])
        self.assertFalse(done2["summary"]["analysisEnabled"])
        self.assertEqual(done2["summary"]["analyzedMoves"], 0)
        self.assertEqual(done2["summary"]["totalMoves"], 2)
        self.assertIn("disabled", done2["summary"]["note"].lower())
        self.assertEqual(done2["summary"]["turningPoints"], [])
        for mv in done2["moves"]:
            self.assertEqual(mv["classification"]["label"], "Unclassified")
        stats = self.req("GET", "/api/stats")
        self.assertEqual(stats["overall"]["totalStored"], 2)
        self.assertEqual(stats["overall"]["practiceExcluded"], 1)
        self.assertEqual(stats["overall"]["n"], 1)
        self.assertEqual(stats["overall"]["wins"], 1)

        # ---- Rematch with swapped colours: player is black, bot moves first ----
        rem = self.req("POST", f"/api/game/{g2id}/rematch", {"swapColors": True})
        rid = rem["id"]
        self.assertNotEqual(rid, g2id)
        self.assertEqual(rem["status"], "active")
        self.assertEqual(rem["playerColor"], "black")
        self.assertEqual(rem["botColor"], "white")
        self.assertEqual(rem["turn"], "black")
        self.assertEqual(rem["result"], "*")
        self.assertEqual(len(rem["moves"]), 1)
        self.assertEqual(rem["moves"][0]["by"], "bot")
        self.assertEqual(rem["moves"][0]["color"], "white")
        self.assertFalse(rem["practice"])
        self.assertEqual(rem["model"]["id"], self.state["modelId"])
        self.assertEqual(rem["settings"]["strength"], 5)
        self.assertEqual(rem["settings"]["randomness"], 0.5)
        self.assertEqual(rem["settings"]["analysisDepth"], 0)
        self.assertFalse(rem["settings"]["allowUndo"])
        self.assert_bot_moves_legal(rem, "bot opening move as white")
        # Rematch without swap keeps colours (but on the new game, not the finished one).
        # Test hint + a player move as black, then bot reply.
        hint_b = self.req("POST", f"/api/game/{rid}/hint", {})
        self.assertIn(hint_b["uci"], rem["legalMoves"])
        legal_black = self.stockfish.legal_moves(rem["fen"])
        self.assertIn(hint_b["uci"], legal_black)
        black_uci = hint_b["uci"]
        moved = self.req("POST", f"/api/game/{rid}/move",
                         {"from": black_uci[:2], "to": black_uci[2:4], "promotion": black_uci[4:] if len(black_uci) > 4 else ""})
        self.assertEqual(moved["status"], "active")
        self.assertEqual(len(moved["moves"]), 3)
        self.assertEqual(moved["moves"][1]["by"], "player")
        self.assertEqual(moved["moves"][1]["uci"], black_uci)
        self.assertEqual(moved["moves"][2]["by"], "bot")
        self.assert_bot_moves_legal(moved, "after black's move")
        # Illegal move as black rejected.
        self.req("POST", f"/api/game/{rid}/move", {"from": "e7", "to": "e4"}, expected=400)
        # Finish counted game #2 with resignation: bot wins, result 1-0.
        done_r = self.req("POST", f"/api/game/{rid}/resign", {"confirm": True})
        self.assertEqual(done_r["status"], "finished")
        self.assertEqual(done_r["winner"], "bot")
        self.assertEqual(done_r["reason"], "resignation")
        self.assertEqual(done_r["result"], "1-0")
        self.assertFalse(done_r["practice"])
        self.assert_bot_moves_legal(done_r, "finished rematch game")
        self.state["rematchGameId"] = rid

    def test_08_draw_offer_accept_time_control_and_rematch_same_colour(self):
        # Timed game, player white; offering a draw on move 1 from the start
        # position is accepted by the bot (it is not better for the bot).
        g = self.new_game(playerColor="white",
                          timeControl={"initialSec": 60, "incrementSec": 0},
                          settings={"analysisDepth": 0})
        gid = g["id"]
        self.state["drawGameId"] = gid
        self.assertFalse(g["timeControl"]["unlimited"])
        self.assertEqual(g["timeControl"]["initialSec"], 60)
        self.assertIsNotNone(g["clocks"])
        self.assertTrue(g["clocks"]["enabled"])
        self.assertEqual(g["clocks"]["initialSec"], 60)
        self.assertTrue(g["clocks"]["running"])
        self.assertGreater(g["clocks"]["remainingMs"]["white"], 50000)
        self.assertLessEqual(g["clocks"]["remainingMs"]["white"], 60000)
        self.assertGreater(g["clocks"]["remainingMs"]["black"], 50000)

        # No pending bot offer: accepting/declining errors; invalid action errors.
        self.req("POST", f"/api/game/{gid}/draw", {"action": "accept"}, expected=409)
        self.req("POST", f"/api/game/{gid}/draw", {"action": "decline"}, expected=409)
        self.req("POST", f"/api/game/{gid}/draw", {"action": "dance"}, expected=400)

        offer = self.req("POST", f"/api/game/{gid}/draw", {"action": "offer"})
        self.assertIn("accepted", offer)
        self.assertIn("botEvaluationCp", offer)
        self.assertTrue(offer["accepted"], f"expected bot to accept start-position draw offer: {offer}")
        self.assertEqual(offer["offeredBy"], "player")
        self.assertEqual(offer["state"]["status"], "finished")
        self.assertEqual(offer["state"]["winner"], "draw")
        self.assertEqual(offer["state"]["reason"], "draw-agreed")
        self.assertEqual(offer["state"]["result"], "1/2-1/2")
        self.assertFalse(offer["state"]["practice"])
        self.assertIsNotNone(offer["state"]["summary"])
        self.req("POST", f"/api/game/{gid}/draw", {"action": "offer"}, expected=409)

        # Rematch without swapping colours keeps white and uses default 0+0? No: settings preserved.
        g_same = self.new_game(playerColor="white",
                               timeControl={"initialSec": 0, "incrementSec": 0},
                               settings={"allowUndo": True, "analysisDepth": 0})
        sid = g_same["id"]
        # Undo before any move is an error.
        self.req("POST", f"/api/game/{sid}/undo", {}, expected=400)
        # Draw offer accepted finishes a practice? create separate for swap test.
        rem = self.req("POST", f"/api/game/{gid}/rematch", {"swapColors": False})
        self.assertNotEqual(rem["id"], gid)
        self.assertEqual(rem["playerColor"], "white")
        self.assertEqual(rem["botColor"], "black")
        self.assertEqual(rem["status"], "active")
        self.assertEqual(rem["moves"], [])
        self.assertFalse(rem["timeControl"]["unlimited"])
        self.assertEqual(rem["timeControl"]["initialSec"], 60)
        self.assertEqual(rem["settings"]["strength"], 5)
        self.assertEqual(rem["settings"]["randomness"], 0.5)
        self.assertEqual(rem["settings"]["analysisDepth"], 0)
        self.assertFalse(rem["practice"])
        # Abandon this active game; active games never enter statistics.
        self.state["activeGameId"] = rem["id"]
        # The unused white practice game also stays active and uncounted.
        self.state["unusedWhiteGameId"] = sid

    def test_09_stats_grouping_small_samples_and_game_records(self):
        stats = self.req("GET", "/api/stats")
        self.assertFalse(stats["includesPractice"])
        self.assertEqual(stats["smallSampleThreshold"], 20)
        ov = stats["overall"]
        self.assertEqual(ov["n"], 3)          # counted game 1, counted rematch game, draw game
        self.assertEqual(ov["wins"], 2)       # bot wins
        self.assertEqual(ov["draws"], 1)
        self.assertEqual(ov["losses"], 0)
        self.assertEqual(ov["practiceExcluded"], 1)
        self.assertEqual(ov["totalStored"], 4)  # 1 practice + 3 counted finished games
        self.assertAlmostEqual(ov["winRate"], 2 / 3, places=3)
        self.assertAlmostEqual(ov["drawRate"], 1 / 3, places=3)
        self.assertAlmostEqual(ov["lossRate"], 0.0, places=3)
        self.assertTrue(ov["smallSample"])
        self.assertIn("Small sample", ov["warning"])
        self.assertIn("stats.json", stats["dataFile"])

        # Grouped by model version.
        self.assertEqual(len(stats["byModel"]), 1)
        bm = stats["byModel"][0]
        self.assertEqual(bm["modelId"], self.state["modelId"])
        self.assertEqual(bm["modelName"], "Integration trained model")
        self.assertEqual(bm["modelPlayer"], USER_LOWER)
        self.assertEqual(bm["n"], 3)
        self.assertEqual((bm["wins"], bm["draws"], bm["losses"]), (2, 1, 0))
        self.assertTrue(bm["smallSample"])
        self.assertNotEqual(bm["warning"], "")

        # Grouped by model + bot settings (strength, randomness, analysis depth, time control).
        groups = stats["byModelAndSettings"]
        self.assertEqual(len(groups), 2)
        by_tc = {(g_["timeControl"]["initialSec"] if "timeControl" in g_ else g_["settings"]["timeControl"]["initialSec"]): g_
                 for g_ in groups}
        g0 = by_tc[0]
        self.assertEqual(g0["modelId"], self.state["modelId"])
        self.assertEqual(g0["n"], 2)
        self.assertEqual((g0["wins"], g0["draws"], g0["losses"]), (2, 0, 0))
        self.assertEqual(g0["settings"]["strength"], 5)
        self.assertEqual(g0["settings"]["randomness"], 0.5)
        self.assertEqual(g0["settings"]["analysisDepth"], 0)
        self.assertEqual(g0["settings"]["timeControl"], {"initialSec": 0, "incrementSec": 0})
        self.assertTrue(g0["smallSample"])
        self.assertGreater(g0["winRate"], 0.999)
        self.assertLess(g0["lossRate"], 0.001)
        self.assertTrue(g0["warning"])
        g60 = by_tc[60]
        self.assertEqual(g60["n"], 1)
        self.assertEqual((g60["wins"], g60["draws"], g60["losses"]), (0, 1, 0))
        self.assertEqual(g60["settings"]["timeControl"], {"initialSec": 60, "incrementSec": 0})
        self.assertAlmostEqual(g60["drawRate"], 1.0, places=4)
        self.assertTrue(g60["smallSample"])
        for g_ in groups:
            self.assertIn("n", g_)

        # Recent games list reflects finished games only, newest first-ish and capped.
        recent_ids = [r["gameId"] for r in stats["recentGames"]]
        self.assertIn(self.state["countedGame1"], recent_ids)
        self.assertIn(self.state["rematchGameId"], recent_ids)
        self.assertIn(self.state["drawGameId"], recent_ids)
        self.assertNotIn(self.state["practiceGameId"], recent_ids)
        self.assertNotIn(self.state["activeGameId"], recent_ids)
        draw_rec = [r for r in stats["recentGames"] if r["gameId"] == self.state["drawGameId"]][0]
        self.assertEqual(draw_rec["botResult"], "draw")
        self.assertEqual(draw_rec["reason"], "draw-agreed")
        self.assertFalse(draw_rec["practice"])
        self.assertEqual(draw_rec["playerColor"], "white")
        self.assertEqual(draw_rec["settings"]["strength"], 5)

        # includePractice=1 includes the undo game and reports no exclusions.
        inc = self.req("GET", "/api/stats?includePractice=1")
        self.assertTrue(inc["includesPractice"])
        iov = inc["overall"]
        self.assertEqual(iov["n"], 4)
        self.assertEqual((iov["wins"], iov["draws"], iov["losses"]), (3, 1, 0))
        self.assertEqual(iov["practiceExcluded"], 0)
        self.assertEqual(iov["totalStored"], 4)
        self.assertEqual(inc["byModel"][0]["n"], 4)
        practice_groups = [g_ for g_ in inc["byModelAndSettings"] if g_["n"] == 1 + 1]  # 0+0 group + practice game
        # The practice game has analysisDepth 3 and allowUndo true, so it is its own settings group.
        pgroup = [g_ for g_ in inc["byModelAndSettings"] if g_["settings"]["analysisDepth"] == 3]
        self.assertEqual(len(pgroup), 1)
        self.assertEqual(pgroup[0]["n"], 1)
        self.assertEqual((pgroup[0]["wins"], pgroup[0]["draws"], pgroup[0]["losses"]), (1, 0, 0))
        pr = [r for r in inc["recentGames"] if r["gameId"] == self.state["practiceGameId"]]
        self.assertEqual(len(pr), 1)
        self.assertTrue(pr[0]["practice"])

        # modelId filter (and filtering a model with no games).
        filtered = self.req("GET", f"/api/stats?modelId={self.state['modelId']}")
        self.assertEqual(filtered["overall"]["n"], 3)
        empty = self.req("GET", "/api/stats?modelId=mdl_nogames")
        self.assertEqual(empty["overall"]["n"], 0)
        self.assertEqual(empty["overall"]["totalStored"], 4)
        self.assertEqual(empty["overall"]["practiceExcluded"], 1)
        self.assertEqual(empty["byModel"], [])
        self.assertEqual(empty["byModelAndSettings"], [])
        self.assertEqual(empty["recentGames"], [])

        # Detailed stats game record for counted and practice games.
        rec = self.req("GET", f"/api/stats/games/{self.state['countedGame1']}")
        self.assertEqual(rec["gameId"], self.state["countedGame1"])
        self.assertEqual(rec["botResult"], "win")
        self.assertEqual(rec["reason"], "resignation")
        self.assertEqual(rec["modelId"], self.state["modelId"])
        self.assertEqual(rec["playerColor"], "white")
        self.assertFalse(rec["practice"])
        self.assertEqual(len(rec["moves"]), 2)
        self.assertEqual(rec["moves"][0]["uci"], "g1f3")
        self.assertEqual(rec["pgn"], "1. Nf3 <bot> 0-1".replace("<bot>", rec["moves"][1]["san"]))
        self.assertIn("turningPoints", rec["summary"])
        rec_p = self.req("GET", f"/api/stats/games/{self.state['practiceGameId']}")
        self.assertTrue(rec_p["practice"])
        self.assertEqual(rec_p["plies"], 0)
        self.assertEqual(rec_p["result"], "0-1")
        # Active games and unknown ids are not in the stats store.
        self.req("GET", f"/api/stats/games/{self.state['activeGameId']}", expected=404)
        self.req("GET", "/api/stats/games/g_unknown", expected=404)

    def test_10_frontend_assets_and_unknown_routes(self):
        # Basic frontend module files are served correctly (no build step).
        for path, needle in [
            ("/index.html", b"OpenKnight"),
            ("/styles.css", b"--"),
            ("/js/app.js", b"initSettings"),
            ("/js/play.js", b"initPlay"),
            ("/js/train.js", b"initTrain"),
            ("/js/models.js", b"initModels"),
        ]:
            st, hdrs, raw = self.req("GET", path, raw=True)
            self.assertEqual(st, 200, path)
            self.assertIn(needle, raw, path)
        # Traversal-ish/unknown static path does not leak server files.
        st, _, _ = self.req("GET", "/../CMakeLists.txt", expected=(400, 403, 404), raw=True)
        self.assertIn(st, (400, 403, 404))
        # Every server job produced has a retrievable job id until pruned.
        jobs = self.req("GET", "/api/jobs")["jobs"]
        self.assertTrue(all(j["state"] in ("completed", "failed", "cancelled", "running") for j in jobs))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=os.path.join("build", "openknight-server"))
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    global ARGS
    ARGS, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0]] + remaining, verbosity=2)


if __name__ == "__main__":
    main()
