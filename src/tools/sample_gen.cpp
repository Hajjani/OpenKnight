// Generates samples/sample_dataset.json: synthetic games between "SamplePlayer"
// and a set of synthetic opponents. The games are produced by a small
// move-preference heuristic (NOT a chess engine: legality comes from Stockfish)
// so the bundled demo dataset does not depend on any real Chess.com account.
//
// Build target: openknight-samplegen
//   openknight-samplegen --engine .engines/stockfish --out samples/sample_dataset.json
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "engine/rules.hpp"
#include "engine/uci_engine.hpp"
#include "util/util.hpp"

using json = nlohmann::json;

namespace {

int pieceValue(char c) {
  switch (std::tolower(static_cast<unsigned char>(c))) {
    case 'p': return 100;
    case 'n': return 320;
    case 'b': return 330;
    case 'r': return 500;
    case 'q': return 900;
    case 'k': return 20000;
    default: return 0;
  }
}

// Purely a move-preference heuristic for generating varied demo games.
double scoreMove(const engine::PositionInfo& info, const std::string& uci, bool stylePlayer, std::mt19937_64& rng) {
  rules::Board b = rules::parseBoard(info.fen);
  int from = rules::squareFromName(uci.substr(0, 2));
  int to = rules::squareFromName(uci.substr(2, 2));
  char moving = b.cells[from];
  char captured = b.cells[to];
  char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(moving)));
  double s = 0.0;
  if (std::tolower(static_cast<unsigned char>(captured)) != 0 && captured != '.' &&
      captured != ' ' && rules::isCaptureMove(b, uci)) {
    s += (stylePlayer ? 0.35 : 0.95) * pieceValue(captured) / 100.0;
  }
  if (uci.size() == 5) s += stylePlayer ? 1.2 : 2.2;  // promotion
  int tf = to & 7, tr = to >> 3;
  double centerDist = std::abs(tf - 3.5) + std::abs(tr - 3.5);  // 0..7
  if (lower == 'n') {
    s += stylePlayer ? (0.55 - 0.06 * centerDist) : (0.15 - 0.03 * centerDist);
    if (tf == 0 || tf == 7) s -= 0.25;  // avoid rim knights
    // Encourage the sample player to develop knights early.
    if (stylePlayer && tr >= 2 && tr <= 5) s += 0.15;
  } else if (lower == 'p') {
    if (stylePlayer && tf >= 2 && tf <= 5) s += 0.28;
    else s += 0.06;
    if (tr >= 4) s -= 0.15;  // don't over-push
  } else if (lower == 'b' || lower == 'q') {
    s += stylePlayer ? (0.18 - 0.03 * centerDist) : (0.30 - 0.04 * centerDist);
  } else if (lower == 'k') {
    bool castle = (uci == "e1g1" || uci == "e1c1" || uci == "e8g8" || uci == "e8c8");
    if (castle) s += stylePlayer ? 0.5 : 0.8;
    else s -= 1.2;
  } else if (lower == 'r') {
    s += stylePlayer ? 0.05 : 0.2;
  }
  std::uniform_real_distribution<double> noise(stylePlayer ? -0.8 : -1.1, stylePlayer ? 0.8 : 1.1);
  s += noise(rng);
  return s;
}

struct Game {
  std::vector<std::string> sans;
  std::string result = "1/2-1/2";  // "1-0", "0-1", "1/2-1/2"
  std::string termination = "draw";
};

Game playGame(engine::UciEngine& engine, bool playerWhite, std::mt19937_64& rng, int maxPlies) {
  Game g;
  engine::PositionInfo info;
  std::string err;
  if (!engine.inspect(engine::kStartFen, {}, info, &err)) {
    std::cerr << "engine inspect failed: " << err << "\n";
    g.termination = "error";
    return g;
  }
  std::map<std::string, int> seen;
  seen[rules::normalizeFenKey(info.fen)]++;
  for (int ply = 0; ply < maxPlies; ++ply) {
    if (info.legalMoves.empty()) {
      if (info.inCheck) {
        // Side to move is checkmated: the other side won.
        bool whiteWon = rules::parseBoard(info.fen).side == 'b';
        g.result = whiteWon ? "1-0" : "0-1";
        g.termination = "checkmate";
      } else {
        g.result = "1/2-1/2";
        g.termination = "stalemate";
      }
      return g;
    }
    rules::Board b = rules::parseBoard(info.fen);
    if (rules::insufficientMaterial(b)) {
      g.result = "1/2-1/2";
      g.termination = "insufficient-material";
      return g;
    }
    if (b.halfmove >= 100) {
      g.result = "1/2-1/2";
      g.termination = "fifty-move";
      return g;
    }
    bool whiteToMove = b.side == 'w';
    bool stylePlayer = (whiteToMove == playerWhite);
    // Noise anneals as the game progresses so demo games tend to finish.
    double noiseScale = std::max(0.15, 1.0 - static_cast<double>(ply) / 55.0);
    std::vector<double> scores;
    for (size_t i = 0; i < info.legalMoves.size(); ++i) {
      scores.push_back(scoreMove(info, info.legalMoves[i], stylePlayer, rng) * noiseScale);
    }
    // Look one half-move ahead for the most promising candidates so games
    // actually reach checkmates: reward checks, mating moves and restricting
    // the opponent's legal moves. (Demo-data heuristic only.)
    std::vector<int> order(scores.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
    const size_t topK = std::min<size_t>(6, order.size());
    std::partial_sort(order.begin(), order.begin() + topK, order.end(),
                      [&](int a, int c) { return scores[a] > scores[c]; });
    std::string uci;
    engine::PositionInfo next;
    bool haveNext = false;
    double best = -1e18;
    for (size_t k = 0; k < topK; ++k) {
      int idx = order[k];
      engine::PositionInfo candNext;
      if (!engine.inspect(info.fen, {info.legalMoves[idx]}, candNext, &err)) continue;
      double adj = scores[idx];
      if (candNext.legalMoves.empty() && candNext.inCheck) {
        adj += 50.0;  // immediate checkmate
      } else if (candNext.inCheck) {
        adj += stylePlayer ? 0.8 : 1.3;
      }
      int oppMoves = static_cast<int>(candNext.legalMoves.size());
      if (oppMoves < 20) adj += 0.05 * (20 - oppMoves);
      if (adj > best) {
        best = adj;
        uci = info.legalMoves[idx];
        next = std::move(candNext);
        haveNext = true;
      }
    }
    if (!haveNext) {
      std::cerr << "engine apply failed: " << err << "\n";
      g.termination = "error";
      return g;
    }
    g.sans.push_back(rules::sanFor(info, uci, next));
    info = std::move(next);
    int& count = seen[rules::normalizeFenKey(info.fen)];
    ++count;
    if (count >= 3) {
      g.result = "1/2-1/2";
      g.termination = "threefold";
      return g;
    }
  }
  g.result = "1/2-1/2";
  g.termination = "move-limit";
  return g;
}

}  // namespace

int main(int argc, char** argv) {
  std::string enginePath = ".engines/stockfish";
  std::string outPath = "samples/sample_dataset.json";
  int gameCount = 24;
  uint64_t seed = 20251231ULL;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--engine" && i + 1 < argc) enginePath = argv[++i];
    else if (a == "--out" && i + 1 < argc) outPath = argv[++i];
    else if (a == "--games" && i + 1 < argc) gameCount = std::atoi(argv[++i]);
    else if (a == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 10);
    else if (a == "--help" || a == "-h") {
      std::cout << "Usage: openknight-samplegen [--engine PATH] [--out FILE] [--games N] [--seed N]\n";
      return 0;
    } else {
      std::cerr << "Unknown argument: " << a << "\n";
      return 2;
    }
  }
  engine::UciEngine engine;
  std::string err;
  if (!engine.start(enginePath, &err, 16)) {
    std::cerr << "Could not start Stockfish at " << enginePath << ": " << err << "\n";
    return 1;
  }
  std::mt19937_64 rng(seed);
  const std::vector<std::string> opponents = {"KnightFan_01", "CenterPawn_02", "RookRider_03", "BishopPair_04",
                                              "QuietQueen_05", "TempoTaker_06"};
  const std::vector<std::string> controls = {"300", "600", "180+2", "600+5"};
  const std::vector<std::string> classes = {"blitz", "rapid", "blitz", "rapid"};
  const int64_t baseEnd = 1761955200LL;  // 2025-11-01T00:00:00Z
  json games = json::array();
  std::set<std::string> seenOurs;  // avoid storing identical games twice
  int attempts = 0;
  while (static_cast<int>(games.size()) < gameCount && attempts < gameCount * 8) {
    ++attempts;
    bool playerWhite = (games.size() % 2 == 0);
    Game g = playGame(engine, playerWhite, rng, 110);
    if (g.termination == "error" || g.sans.size() < 8) continue;
    std::string pgn;
    for (const auto& s : g.sans) {
      if (!pgn.empty()) pgn += ' ';
      pgn += s;
    }
    if (!seenOurs.insert(pgn).second) continue;
    int idx = static_cast<int>(games.size());
    std::string opponent = opponents[static_cast<size_t>(idx) % opponents.size()];
    std::string white = playerWhite ? "SamplePlayer" : opponent;
    std::string black = playerWhite ? opponent : "SamplePlayer";
    std::string playerResult = g.result == "1/2-1/2" ? "draw"
                               : ((g.result == "1-0") == playerWhite ? "win" : "loss");
    int64_t endTime = baseEnd + static_cast<int64_t>(idx) * 2 * 86400 + (idx % 5) * 3600;
    json gj{{"uuid", "sample-" + std::to_string(1000 + idx)},
            {"url", ""},
            {"white", white},
            {"black", black},
            {"playerColor", playerWhite ? "white" : "black"},
            {"playerResult", playerResult},
            {"result", g.result},
            {"timeClass", classes[static_cast<size_t>(idx) % classes.size()]},
            {"timeControl", controls[static_cast<size_t>(idx) % controls.size()]},
            {"rated", idx % 4 != 3},
            {"eco", ""},
            {"rules", "chess"},
            {"endTime", endTime},
            {"endedAt", util::isoFromUnix(endTime)},
            {"playerRating", 1180 + (idx % 5) * 12},
            {"opponentRating", 1160 + (idx % 7) * 15},
            {"opponent", opponent},
            {"pgn", pgn}};
    games.push_back(gj);
  }
  json dataset{{"format", "openknight-dataset"},
               {"formatVersion", 1},
               {"exportedAt", util::nowIso8601()},
               {"name", "Sample: synthetic games (bundled, no lookup needed)"},
               {"player", "SamplePlayer"},
               {"source", "sample"},
               {"dateRange", {{"from", "2025-11-01"}, {"to", "2025-12-01"}}},
               {"filters", {{"dateFrom", ""}, {"dateTo", ""}, {"color", "any"}, {"timeClass", "all"}, {"rated", "all"},
                            {"result", "all"}, {"opponent", ""}, {"maxGames", 300}}},
               {"stats", {{"games", games.size()}, {"skipped", 0}, {"skipReasons", json::object()}}},
               {"games", games}};

  std::filesystem::path out(outPath);
  if (out.has_parent_path()) std::filesystem::create_directories(out.parent_path());
  std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
  if (!f) {
    std::cerr << "Cannot write " << outPath << "\n";
    return 1;
  }
  f << dataset.dump(1);
  std::cout << "Wrote " << games.size() << " sample games to " << outPath << "\n";
  return 0;
}
