#include "app/game.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>
#include <thread>

#include "engine/rules.hpp"
#include "util/util.hpp"

using json = nlohmann::json;

namespace app {

namespace {

json thresholdsToJson(const analysis::Thresholds& t) {
  return json{{"best", t.best},       {"great", t.great},         {"good", t.good},
              {"inaccuracy", t.inaccuracy}, {"mistake", t.mistake}, {"brilliant", t.brilliant}};
}

json classToJson(const analysis::ClassifiedMove& c) {
  return json{{"classified", c.classified},
              {"label", c.classified ? c.label : "Unclassified"},
              {"loss", std::round(c.loss * 100.0) / 100.0},
              {"winBefore", std::round(c.winBefore * 10.0) / 10.0},
              {"winAfter", std::round(c.winAfter * 10.0) / 10.0},
              {"cpBefore", c.cpBefore},
              {"cpAfter", c.cpAfter},
              {"mateBefore", c.mateBefore},
              {"mateAfter", c.mateAfter},
              {"bestUci", c.bestUci},
              {"bestSan", c.bestSan},
              {"depth", c.depth},
              {"sacrifice", c.sacrifice},
              {"book", c.book}};
}

std::string lowerAscii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool isUciShape(const std::string& s) {
  if (s.size() != 4 && s.size() != 5) return false;
  if (s[0] < 'a' || s[0] > 'h' || s[2] < 'a' || s[2] > 'h') return false;
  if (s[1] < '1' || s[1] > '8' || s[3] < '1' || s[3] > '8') return false;
  if (s.size() == 5 && std::string("nbrq").find(s[4]) == std::string::npos) return false;
  return true;
}

}  // namespace

struct GameManager::Impl {
  std::string id;
  std::string createdAt;
  std::string modelId, modelName, modelPlayer;
  style::StyleModel model;
  BotSettings bot;
  TimeControl tc;

  int playerColor = 0;  // 0 = white, 1 = black
  bool timed = false;
  double remainingMs[2] = {0, 0};
  int64_t incrementMs = 0;
  int64_t clockStampMs = 0;

  engine::PositionInfo current;
  std::vector<std::string> history;
  struct MoveRecord {
    int ply = 0;
    std::string uci, san;
    int color = 0;
    bool byPlayer = false;
    analysis::ClassifiedMove cls;
    std::string fenAfter;
  };
  std::vector<MoveRecord> moves;
  std::map<std::string, int> repetition;
  json lastBotMove = nullptr;
  bool pendingDrawOffer = false;
  std::string status = "active";
  std::string result = "*";
  std::string winner;
  std::string reason;
  bool practice = false;
  bool statsRecorded = false;
  std::map<std::string, engine::Analysis> analysisCache;
  std::vector<std::string> analysisErrors;
  std::mt19937_64 rng;
  json summary = nullptr;
  std::string pgn;

  engine::EngineService* eng = nullptr;
  Store* store = nullptr;

  int sideToMove() const { return rules::parseBoard(current.fen).side == 'b' ? 1 : 0; }
  int botColor() const { return 1 - playerColor; }
  bool finished() const { return status == "finished"; }

  json moveJson(const MoveRecord& m) const {
    return json{{"ply", m.ply},        {"uci", m.uci},
                {"san", m.san},        {"color", m.color == 0 ? "white" : "black"},
                {"by", m.byPlayer ? "player" : "bot"}, {"fenAfter", m.fenAfter},
                {"classification", classToJson(m.cls)}};
  }

  json settingsJson() const {
    return json{{"strength", bot.strength},
                {"randomness", bot.randomness},
                {"moveDelayMs", bot.moveDelayMs},
                {"analysisDepth", bot.analysisDepth},
                {"allowUndo", bot.allowUndo},
                {"thresholds", thresholdsToJson(bot.thresholds)}};
  }

  void finishGame(const std::string& winner_, const std::string& reason_, int64_t now);
  void updateClocks(int64_t now) {
    if (status != "active" || !timed) return;
    int turn = sideToMove();
    int64_t elapsed = std::max<int64_t>(0, now - clockStampMs);
    clockStampMs = now;
    remainingMs[turn] -= static_cast<double>(elapsed);
    if (remainingMs[turn] <= 0.0) {
      remainingMs[turn] = 0.0;
      finishGame(turn == playerColor ? "bot" : "player", "timeout", now);
    }
  }

  engine::Analysis analysisFor(const std::string& fen, int depth) {
    auto it = analysisCache.find(fen);
    if (it != analysisCache.end()) return it->second;
    std::string err;
    engine::Analysis a = eng->analyze(fen, depth, &err);
    if (!a.valid) {
      std::string msg = "Engine analysis unavailable: " + (err.empty() ? "no result" : err);
      if (std::find(analysisErrors.begin(), analysisErrors.end(), msg) == analysisErrors.end() && analysisErrors.size() < 3) {
        analysisErrors.push_back(msg);
      }
    }
    analysisCache[fen] = a;
    return a;
  }

  analysis::ClassifiedMove classifyMove(const std::string& fenBefore, const std::string& uci,
                                        const engine::PositionInfo& after, const std::vector<std::string>& historyBefore,
                                        const std::string& playedSan) {
    analysis::ClassifiedMove c;
    if (bot.analysisDepth <= 0) return c;
    engine::Analysis before = analysisFor(fenBefore, bot.analysisDepth);
    if (!before.valid) return c;
    engine::Analysis afterA = analysisFor(after.fen, bot.analysisDepth);
    if (!afterA.valid) return c;
    bool book = analysis::isBookMove(historyBefore, uci);
    c = analysis::classify(uci, before, afterA, book, fenBefore, bot.thresholds);
    if (c.classified) c.bestSan = (c.bestUci == uci) ? playedSan : c.bestUci;
    return c;
  }

  json computeSummary() const {
    json tp = json::array();
    std::vector<const MoveRecord*> classified;
    for (const auto& m : moves) {
      if (m.cls.classified) classified.push_back(&m);
    }
    std::stable_sort(classified.begin(), classified.end(),
                     [](const MoveRecord* a, const MoveRecord* b) { return a->cls.loss > b->cls.loss; });
    double tpHurdle = std::max(bot.thresholds.good, 1.0);
    for (const MoveRecord* m : classified) {
      if (tp.size() >= 3) break;
      if (m->cls.loss < tpHurdle) break;
      tp.push_back(json{{"ply", m->ply}, {"san", m->san}, {"uci", m->uci},
                        {"by", m->byPlayer ? "player" : "bot"}, {"color", m->color == 0 ? "white" : "black"},
                        {"label", m->cls.label}, {"loss", std::round(m->cls.loss * 100.0) / 100.0},
                        {"winBefore", std::round(m->cls.winBefore * 10.0) / 10.0},
                        {"winAfter", std::round(m->cls.winAfter * 10.0) / 10.0},
                        {"cpBefore", m->cls.cpBefore}, {"cpAfter", m->cls.cpAfter},
                        {"bestUci", m->cls.bestUci}, {"bestSan", m->cls.bestSan}});
    }
    json playerCounts = json::object(), botCounts = json::object();
    for (const auto& m : moves) {
      if (!m.cls.classified) continue;
      json& bucket = m.byPlayer ? playerCounts : botCounts;
      bucket[m.cls.label] = bucket.value(m.cls.label, 0) + 1;
    }
    bool enabled = bot.analysisDepth > 0;
    std::string note;
    if (!enabled) {
      note = "Engine analysis was disabled for this game; no move classifications are available.";
    } else if (classified.empty()) {
      note = "No engine analysis was available for this game; moves remain unclassified.";
    } else {
      note = "Classifications come from Stockfish at analysis depth " + std::to_string(bot.analysisDepth) +
             " using the thresholds configured for this game. They are heuristic labels that vary by engine, depth and position.";
    }
    return json{{"turningPoints", tp},
                {"labelCounts", {{"player", playerCounts}, {"bot", botCounts}}},
                {"analyzedMoves", classified.size()},
                {"totalMoves", moves.size()},
                {"analysisEnabled", enabled},
                {"note", note}};
  }

  // Current position winning chances (from White's perspective) for the eval
  // stripe beside the board. Uses the same cached Stockfish analysis as move
  // classification, so no extra search is needed after a move.
  json evaluationJson() {
    auto make = [](bool available, const std::string& source, double whiteWin, int whiteCp, int mateForWhite,
                   int depth) {
      double clamped = std::max(0.0, std::min(100.0, whiteWin));
      double whitePct = std::round(clamped * 10.0) / 10.0;
      double blackPct = std::round((100.0 - whitePct) * 10.0) / 10.0;
      return json{{"available", available},
                  {"source", source},
                  {"whiteWinPct", whitePct},
                  {"blackWinPct", blackPct},
                  {"whiteCp", whiteCp},
                  {"mateForWhite", mateForWhite},
                  {"depth", depth}};
    };
    if (bot.analysisDepth <= 0) return make(false, "analysis-disabled", 50.0, 0, 0, 0);
    if (moves.empty()) {
      // Starting position is equal; avoid an unnecessary engine search.
      return make(true, "start", 50.0, 0, 0, bot.analysisDepth);
    }
    engine::Analysis a = analysisFor(current.fen, bot.analysisDepth);
    if (a.valid) {
      int turn = sideToMove();
      double stmWin = analysis::winPercent(a.scoreCp, a.mateIn);
      double whiteWin = turn == 0 ? stmWin : 100.0 - stmWin;
      int whiteCp = turn == 0 ? a.scoreCp : -a.scoreCp;
      int mateForWhite = turn == 0 ? a.mateIn : -a.mateIn;
      return make(true, "stockfish", whiteWin, whiteCp, mateForWhite, a.depth);
    }
    if (finished()) {
      if (winner == "draw") return make(true, "result", 50.0, 0, 0, 0);
      int winnerColor = (winner == "player") ? playerColor : botColor();
      return make(true, "result", winnerColor == 0 ? 100.0 : 0.0, 0, 0, 0);
    }
    return make(false, "unavailable", 50.0, 0, 0, 0);
  }

  json recordJson(int64_t now) const {
    json mv = json::array();
    for (const auto& m : moves) mv.push_back(moveJson(m));
    return json{{"gameId", id},
                {"startedAt", createdAt},
                {"finishedAt", util::nowIso8601()},
                {"modelId", modelId},
                {"modelName", modelName},
                {"modelPlayer", modelPlayer},
                {"playerColor", playerColor == 0 ? "white" : "black"},
                {"botColor", botColor() == 0 ? "white" : "black"},
                {"settings", settingsJson()},
                {"timeControl", {{"initialSec", tc.initialSec}, {"incrementSec", tc.incrementSec}}},
                {"practice", practice},
                {"status", status},
                {"result", result},
                {"winner", winner},
                {"reason", reason},
                {"botResult", winner == "bot" ? "win" : (winner == "player" ? "loss" : "draw")},
                {"plies", moves.size()},
                {"moves", mv},
                {"summary", summary == nullptr ? json::object() : summary},
                {"pgn", pgn},
                {"engine", eng ? eng->name() : std::string("")},
                {"finishedAtMs", now}};
  }

  std::string pgnString() const {
    std::string out;
    for (const auto& m : moves) {
      if (m.color == 0) {
        out += std::to_string((m.ply + 1) / 2) + ". ";
      }
      out += m.san + " ";
    }
    out += result;
    return out;
  }

  json stateJson(int64_t now) {
    updateClocks(now);
    int turn = sideToMove();
    json mv = json::array();
    for (const auto& m : moves) mv.push_back(moveJson(m));
    json last = nullptr;
    if (!moves.empty()) last = moveJson(moves.back());
    json clocks = nullptr;
    if (timed) {
      clocks = json{{"enabled", true},
                    {"initialSec", tc.initialSec},
                    {"incrementMs", incrementMs},
                    {"remainingMs", {{"white", static_cast<int64_t>(std::llround(remainingMs[0]))},
                                     {"black", static_cast<int64_t>(std::llround(remainingMs[1]))}}},
                    {"serverTimeMs", now},
                    {"running", status == "active"}};
    }
    return json{{"id", id},
                {"createdAt", createdAt},
                {"status", status},
                {"result", result},
                {"winner", winner},
                {"reason", reason},
                {"practice", practice},
                {"model", {{"id", modelId}, {"name", modelName}, {"player", modelPlayer}}},
                {"settings", settingsJson()},
                {"timeControl", {{"initialSec", tc.initialSec}, {"incrementSec", tc.incrementSec}, {"unlimited", !timed}}},
                {"playerColor", playerColor == 0 ? "white" : "black"},
                {"botColor", botColor() == 0 ? "white" : "black"},
                {"fen", current.fen},
                {"turn", turn == 0 ? "white" : "black"},
                {"inCheck", current.inCheck},
                {"legalMoves", current.legalMoves},
                {"moves", mv},
                {"lastMove", last},
                {"lastBotMove", lastBotMove},
                {"pendingDrawOffer", pendingDrawOffer && !finished()},
                {"clocks", clocks},
                {"engine", {{"name", eng ? eng->name() : std::string("")}}},
                {"analysis", {{"enabled", bot.analysisDepth > 0}, {"depth", bot.analysisDepth}, {"errors", analysisErrors}}},
                {"evaluation", evaluationJson()},
                {"summary", summary}};
  }

  // Returns true when the game ended on the current position.
  bool checkTermination(int64_t now) {
    int mover = 1 - sideToMove();
    std::string moverName = mover == playerColor ? "player" : "bot";
    if (current.legalMoves.empty()) {
      if (current.inCheck) finishGame(moverName, "checkmate", now);
      else finishGame("draw", "stalemate", now);
      return true;
    }
    rules::Board b = rules::parseBoard(current.fen);
    if (rules::insufficientMaterial(b)) {
      finishGame("draw", "insufficient-material", now);
      return true;
    }
    if (b.halfmove >= 100) {
      finishGame("draw", "fifty-move", now);
      return true;
    }
    if (repetition[rules::normalizeFenKey(current.fen)] >= 3) {
      finishGame("draw", "threefold", now);
      return true;
    }
    return false;
  }

  void applyPlayerMove(const std::string& from, const std::string& to, const std::string& promotion, int64_t now) {
    updateClocks(now);
    if (finished()) throw GameError(409, "The game is already over.");
    if (sideToMove() != playerColor) throw GameError(409, "It is not your turn.");
    std::string uci = lowerAscii(from) + lowerAscii(to) + lowerAscii(promotion);
    if (!isUciShape(uci)) throw GameError(400, "Illegal move (malformed coordinates).");
    if (std::find(current.legalMoves.begin(), current.legalMoves.end(), uci) == current.legalMoves.end()) {
      throw GameError(400, "Illegal move.");
    }
    engine::PositionInfo before = current;
    std::vector<std::string> historyBefore = history;
    engine::PositionInfo next;
    std::string err;
    if (!eng->inspect(before.fen, {uci}, next, &err)) throw GameError(503, "Stockfish failed to apply the move: " + err);

    std::string san = rules::sanFor(before, uci, next);
    history.push_back(uci);
    current = next;
    repetition[rules::normalizeFenKey(current.fen)]++;
    remainingMs[playerColor] += static_cast<double>(incrementMs);
    clockStampMs = now;

    MoveRecord rec;
    rec.ply = static_cast<int>(moves.size()) + 1;
    rec.uci = uci;
    rec.san = san;
    rec.color = playerColor;
    rec.byPlayer = true;
    rec.fenAfter = next.fen;
    rec.cls = classifyMove(before.fen, uci, next, historyBefore, san);
    moves.push_back(std::move(rec));
    lastBotMove = nullptr;
    pendingDrawOffer = false;
    if (checkTermination(now)) return;
    applyBotMove(now);
  }

  void applyBotMove(int64_t now) {
    if (finished()) return;
    if (sideToMove() == playerColor) return;
    if (bot.moveDelayMs > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(bot.moveDelayMs));
    }
    now = util::nowMs();
    updateClocks(now);
    if (finished()) return;

    const std::vector<std::string>& legal = current.legalMoves;
    if (legal.empty()) return;
    const int bColor = botColor();
    json info;
    info["fallback"] = false;
    info["strength"] = bot.strength;
    double temperature = bot.randomness + (10 - bot.strength) * 0.35;
    info["temperature"] = std::round(temperature * 100.0) / 100.0;
    info["type"] = "style-model";

    std::string uci;
    bool usedFallback = false;
    std::vector<float> scores = style::scoreMoves(model, current.fen, legal, bColor);
    int idx = -1;
    if (scores.size() == legal.size() && !scores.empty()) {
      idx = style::chooseMoveIndex(scores, temperature, rng);
    }
    if (idx < 0 || idx >= static_cast<int>(legal.size())) {
      usedFallback = true;
    } else {
      uci = legal[idx];
      // Defensive validation: the candidate must be an actual legal move.
      if (!isUciShape(uci) || std::find(legal.begin(), legal.end(), uci) == legal.end()) usedFallback = true;
    }
    if (usedFallback) {
      std::uniform_int_distribution<size_t> pick(0, legal.size() - 1);
      uci = legal[pick(rng)];
      info["fallback"] = true;
      info["note"] = "Style model failed to produce a usable move; played a uniformly random legal move.";
      info["type"] = "random-fallback";
    }

    engine::PositionInfo before = current;
    std::vector<std::string> historyBefore = history;
    engine::PositionInfo next;
    std::string err;
    if (!eng->inspect(before.fen, {uci}, next, &err)) {
      // Engine rejected/failed: try a random legal fallback (still via Stockfish).
      std::uniform_int_distribution<size_t> pick(0, legal.size() - 1);
      uci = legal[pick(rng)];
      info["fallback"] = true;
      info["note"] = "Selected move could not be applied; played a uniformly random legal move.";
      info["type"] = "random-fallback";
      if (!eng->inspect(before.fen, {uci}, next, &err)) {
        throw GameError(503, "Stockfish failed to apply the bot move: " + err);
      }
    }

    std::string san = rules::sanFor(before, uci, next);
    history.push_back(uci);
    current = next;
    repetition[rules::normalizeFenKey(current.fen)]++;
    remainingMs[bColor] += static_cast<double>(incrementMs);
    clockStampMs = util::nowMs();

    MoveRecord rec;
    rec.ply = static_cast<int>(moves.size()) + 1;
    rec.uci = uci;
    rec.san = san;
    rec.color = bColor;
    rec.byPlayer = false;
    rec.fenAfter = next.fen;
    rec.cls = classifyMove(before.fen, uci, next, historyBefore, san);
    moves.push_back(std::move(rec));

    info["ply"] = moves.size();
    info["uci"] = uci;
    info["san"] = san;
    info["from"] = uci.substr(0, 2);
    info["to"] = uci.substr(2, 2);
    info["promotion"] = uci.size() == 5 ? std::string(1, uci[4]) : "";
    info["color"] = bColor == 0 ? "white" : "black";
    info["classification"] = classToJson(moves.back().cls);
    lastBotMove = info;

    if (checkTermination(now)) return;
    // The bot sometimes offers a draw when it evaluates its position as
    // clearly worse (its own perspective <= -2.50 pawns at depth 6). The
    // player may accept or decline; moving on the board declines implicitly.
    if (bot.analysisDepth > 0) {
      engine::Analysis eval = eng->analyze(current.fen, 6, nullptr);
      if (eval.valid) {
        int stm = sideToMove();
        int stmCp = 0;
        if (eval.mateIn != 0) stmCp = eval.mateIn > 0 ? 10000 : -10000;
        else stmCp = eval.scoreCp;
        int botCp = stm == bColor ? stmCp : -stmCp;
        if (botCp <= -250 && botCp > -1500) pendingDrawOffer = true;
      }
    }
  }
};

void GameManager::Impl::finishGame(const std::string& winner_, const std::string& reason_, int64_t now) {
  if (status == "finished") return;
  status = "finished";
  winner = winner_;
  reason = reason_;
  if (winner == "draw") result = "1/2-1/2";
  else if (winner == "player") result = playerColor == 0 ? "1-0" : "0-1";
  else result = playerColor == 0 ? "0-1" : "1-0";
  summary = computeSummary();
  pgn = pgnString();
  if (!statsRecorded) {
    statsRecorded = true;
    store->addCompletedGame(recordJson(now), nullptr);
  }
}

// ---------------------------------------------------------------------------
// GameManager
// ---------------------------------------------------------------------------
GameManager::GameManager(engine::EngineService& engine, Store& store) : engine_(engine), store_(store) {}
GameManager::~GameManager() = default;

BotSettings GameManager::validateBotSettings(const json& j) {
  BotSettings s;
  if (!j.is_null() && !j.is_object()) throw GameError(400, "settings must be an object");
  if (j.is_object()) {
    auto readInt = [&](const char* key, int lo, int hi, int& out) {
      if (!j.contains(key)) return;
      if (!j[key].is_number_integer()) throw GameError(400, std::string(key) + " must be an integer");
      int v = j[key].get<int>();
      if (v < lo || v > hi) throw GameError(400, std::string(key) + " must be between " + std::to_string(lo) + " and " + std::to_string(hi));
      out = v;
    };
    readInt("strength", 1, 10, s.strength);
    readInt("moveDelayMs", 0, 5000, s.moveDelayMs);
    readInt("analysisDepth", 0, 20, s.analysisDepth);
    if (j.contains("randomness")) {
      if (!j["randomness"].is_number()) throw GameError(400, "randomness must be a number");
      s.randomness = j["randomness"].get<double>();
      if (!(s.randomness >= 0 && s.randomness <= 2)) throw GameError(400, "randomness must be between 0 and 2");
    }
    if (j.contains("allowUndo")) {
      if (!j["allowUndo"].is_boolean()) throw GameError(400, "allowUndo must be a boolean");
      s.allowUndo = j["allowUndo"].get<bool>();
    }
    if (j.contains("thresholds")) {
      const json& t = j["thresholds"];
      if (!t.is_object()) throw GameError(400, "thresholds must be an object");
      auto readD = [&](const char* key, double& out) {
        if (!t.contains(key)) return;
        if (!t[key].is_number()) throw GameError(400, std::string("thresholds.") + key + " must be a number");
        out = t[key].get<double>();
      };
      readD("best", s.thresholds.best);
      readD("great", s.thresholds.great);
      readD("good", s.thresholds.good);
      readD("inaccuracy", s.thresholds.inaccuracy);
      readD("mistake", s.thresholds.mistake);
      readD("brilliant", s.thresholds.brilliant);
      std::string terr = analysis::validateThresholds(s.thresholds);
      if (!terr.empty()) throw GameError(400, terr);
    }
  }
  return s;
}

TimeControl GameManager::validateTimeControl(const json& j) {
  TimeControl t;
  if (!j.is_null() && !j.is_object()) throw GameError(400, "timeControl must be an object");
  if (j.is_object()) {
    if (j.contains("initialSec")) {
      if (!j["initialSec"].is_number_integer()) throw GameError(400, "timeControl.initialSec must be an integer");
      t.initialSec = j["initialSec"].get<int>();
      if (!(t.initialSec == 0 || (t.initialSec >= 10 && t.initialSec <= 10800))) {
        throw GameError(400, "timeControl.initialSec must be 0 (unlimited) or between 10 and 10800 seconds");
      }
    }
    if (j.contains("incrementSec")) {
      if (!j["incrementSec"].is_number_integer()) throw GameError(400, "timeControl.incrementSec must be an integer");
      t.incrementSec = j["incrementSec"].get<int>();
      if (t.incrementSec < 0 || t.incrementSec > 180) throw GameError(400, "timeControl.incrementSec must be between 0 and 180");
    }
  }
  return t;
}

std::shared_ptr<GameManager::Impl> GameManager::findLocked(const std::string& id) {
  auto it = games_.find(id);
  if (it == games_.end()) throw GameError(404, "Game not found (it may have expired). Start a new game.");
  return it->second;
}

json GameManager::newGameLocked(const NewGameRequest& req) {
  if (req.playerColor != "white" && req.playerColor != "black" && req.playerColor != "random") {
    throw GameError(400, "playerColor must be white, black or random");
  }
  auto model = store_.getModel(req.modelId);
  if (!model) throw GameError(404, "Selected style model was not found. Train or import a model first.");
  engine::PositionInfo start;
  std::string err;
  if (!engine_.inspect(engine::kStartFen, {}, start, &err)) throw GameError(503, err);

  auto g = std::make_shared<Impl>();
  g->eng = &engine_;
  g->store = &store_;
  g->createdAt = util::nowIso8601();
  g->modelId = req.modelId;
  g->model = *model;
  g->modelName = model->meta.name;
  g->modelPlayer = model->meta.player;
  g->bot = req.bot;
  g->tc = req.tc;
  uint64_t seed = static_cast<uint64_t>(util::nowMs()) ^ (static_cast<uint64_t>(std::random_device{}()) << 16);
  g->rng.seed(seed);
  if (req.playerColor == "white") g->playerColor = 0;
  else if (req.playerColor == "black") g->playerColor = 1;
  else g->playerColor = static_cast<int>(g->rng() % 2);
  g->timed = req.tc.initialSec > 0;
  g->remainingMs[0] = g->remainingMs[1] = static_cast<double>(req.tc.initialSec) * 1000.0;
  g->incrementMs = static_cast<int64_t>(req.tc.incrementSec) * 1000;
  g->clockStampMs = util::nowMs();
  g->current = start;
  g->repetition[rules::normalizeFenKey(start.fen)] = 1;

  for (int attempt = 0; attempt < 10; ++attempt) {
    g->id = "g_" + util::randomHex(8);
    if (!games_.count(g->id)) break;
  }

  int64_t now = util::nowMs();
  if (g->playerColor == 1) {
    // Bot plays white: make the first move before returning the game.
    g->applyBotMove(now);
  }
  json state = g->stateJson(util::nowMs());
  games_[g->id] = g;
  order_.push_back(g->id);
  while (order_.size() > 30) {
    std::string old = order_.front();
    order_.pop_front();
    games_.erase(old);
  }
  return state;
}

json GameManager::newGame(const NewGameRequest& req) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return newGameLocked(req);
}

json GameManager::getState(const std::string& id) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  return g->stateJson(util::nowMs());
}

json GameManager::makeMove(const std::string& id, const std::string& from, const std::string& to,
                           const std::string& promotion) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  g->applyPlayerMove(from, to, promotion, util::nowMs());
  return g->stateJson(util::nowMs());
}

json GameManager::undo(const std::string& id) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  int64_t now = util::nowMs();
  g->updateClocks(now);
  if (g->finished()) throw GameError(409, "The game is already over; undo is not available.");
  if (!g->bot.allowUndo) {
    throw GameError(400, "Undo is disabled for this game. Enable the practice undo setting before starting a new game.");
  }
  bool hasPlayerMove = false;
  for (const auto& m : g->moves) {
    if (m.byPlayer) hasPlayerMove = true;
  }
  if (!hasPlayerMove) throw GameError(400, "Nothing to undo.");
  // Remove the last bot move (if any) and the last player move.
  bool removedPlayer = false;
  while (!g->moves.empty() && !removedPlayer) {
    const auto& last = g->moves.back();
    if (last.byPlayer) removedPlayer = true;
    // decrement repetition for the position that is being left
    auto it = g->repetition.find(rules::normalizeFenKey(last.fenAfter));
    if (it != g->repetition.end()) {
      if (--(it->second) <= 0) g->repetition.erase(it);
    }
    g->moves.pop_back();
    g->history.pop_back();
  }
  if (!removedPlayer) throw GameError(400, "Nothing to undo.");
  engine::PositionInfo info;
  std::string err;
  if (!engine_.inspect(engine::kStartFen, g->history, info, &err)) throw GameError(503, "Stockfish failed to restore the position: " + err);
  g->current = info;
  g->practice = true;
  g->lastBotMove = nullptr;
  g->clockStampMs = now;
  return g->stateJson(util::nowMs());
}

json GameManager::resign(const std::string& id, bool confirm) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  if (!confirm) throw GameError(400, "Resignation requires explicit confirmation (confirm: true).");
  int64_t now = util::nowMs();
  g->updateClocks(now);
  if (g->finished()) throw GameError(409, "The game is already over.");
  g->finishGame("bot", "resignation", now);
  return g->stateJson(util::nowMs());
}

json GameManager::offerDraw(const std::string& id) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  int64_t now = util::nowMs();
  g->updateClocks(now);
  if (g->finished()) throw GameError(409, "The game is already over.");
  if (g->pendingDrawOffer) {
    // The bot already offered a draw: offering back accepts it.
    g->pendingDrawOffer = false;
    g->finishGame("draw", "draw-agreed", now);
    return json{{"accepted", true}, {"offeredBy", "both"}, {"botEvaluationCp", 0},
                {"message", "You accepted the bot's draw offer. Game drawn."}, {"state", g->stateJson(util::nowMs())}};
  }
  // Bot evaluates the current position quickly (depth 8) and accepts only if
  // it is not better by more than 0.20 pawns (documented in the UI/README).
  engine::Analysis a = engine_.analyze(g->current.fen, 8, nullptr);
  bool accepted = false;
  int botEval = 0;
  if (a.valid) {
    int stm = g->sideToMove();
    if (a.mateIn != 0) {
      int stmEval = a.mateIn > 0 ? 10000 : -10000;
      botEval = stm == g->botColor() ? stmEval : -stmEval;
    } else {
      botEval = stm == g->botColor() ? a.scoreCp : -a.scoreCp;
    }
    accepted = botEval <= 20;
  }
  if (accepted) {
    g->finishGame("draw", "draw-agreed", now);
    return json{{"accepted", true}, {"offeredBy", "player"}, {"botEvaluationCp", botEval},
                {"message", "The bot accepted your draw offer. Game drawn."}, {"state", g->stateJson(util::nowMs())}};
  }
  return json{{"accepted", false}, {"offeredBy", "player"}, {"botEvaluationCp", botEval},
              {"message", a.valid ? "The bot declined your draw offer (it evaluates its position as better than -0.20 pawns for it)."
                                  : "The bot declined your draw offer because the position could not be evaluated."},
              {"state", g->stateJson(util::nowMs())}};
}

json GameManager::respondDraw(const std::string& id, bool accept) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  int64_t now = util::nowMs();
  g->updateClocks(now);
  if (g->finished()) throw GameError(409, "The game is already over.");
  if (!g->pendingDrawOffer) throw GameError(409, "The bot has not offered a draw.");
  g->pendingDrawOffer = false;
  if (accept) {
    g->finishGame("draw", "draw-agreed", now);
    return json{{"accepted", true}, {"offeredBy", "bot"}, {"message", "You accepted the bot's draw offer. Game drawn."},
                {"state", g->stateJson(util::nowMs())}};
  }
  return json{{"accepted", false}, {"offeredBy", "bot"}, {"message", "You declined the bot's draw offer."},
              {"state", g->stateJson(util::nowMs())}};
}

json GameManager::rematch(const std::string& id, bool swapColors) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  NewGameRequest req;
  req.modelId = g->modelId;
  req.bot = g->bot;
  req.tc = g->tc;
  req.playerColor = ((g->playerColor == 0) != swapColors) ? "white" : "black";
  return newGameLocked(req);
}

json GameManager::hint(const std::string& id) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  int64_t now = util::nowMs();
  g->updateClocks(now);
  if (g->finished()) throw GameError(409, "The game is already over.");
  if (g->sideToMove() != g->playerColor) throw GameError(409, "Hints are available on your turn.");
  const auto& legal = g->current.legalMoves;
  if (legal.empty()) throw GameError(409, "No legal moves available.");
  std::vector<float> scores = style::scoreMoves(g->model, g->current.fen, legal, g->playerColor);
  bool fallback = scores.size() != legal.size() || scores.empty();
  int idx = -1;
  if (!fallback) idx = style::chooseMoveIndex(scores, 0.0, g->rng);
  if (idx < 0 || idx >= static_cast<int>(legal.size())) {
    fallback = true;
    idx = static_cast<int>(g->rng() % legal.size());
  }
  std::string uci = legal[idx];
  double prob = 0.0;
  json top = json::array();
  if (!fallback) {
    double mx = *std::max_element(scores.begin(), scores.end());
    double sum = 0.0;
    std::vector<double> w(scores.size());
    for (size_t i = 0; i < scores.size(); ++i) {
      w[i] = std::exp(static_cast<double>(scores[i]) - mx);
      sum += w[i];
    }
    prob = w[idx] / sum;
    std::vector<int> order(scores.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
    std::partial_sort(order.begin(), order.begin() + std::min<size_t>(3, order.size()), order.end(),
                      [&](int a, int b) { return scores[a] > scores[b]; });
    for (size_t i = 0; i < order.size() && i < 3; ++i) {
      top.push_back(json{{"uci", legal[order[i]]}, {"probability", std::round((w[order[i]] / sum) * 1000.0) / 1000.0}});
    }
  }
  engine::PositionInfo next;
  std::string err;
  std::string san = uci;
  if (engine_.inspect(g->current.fen, {uci}, next, &err)) san = rules::sanFor(g->current, uci, next);
  return json{{"uci", uci},
              {"san", san},
              {"from", uci.substr(0, 2)},
              {"to", uci.substr(2, 2)},
              {"promotion", uci.size() == 5 ? std::string(1, uci[4]) : ""},
              {"probability", std::round(prob * 1000.0) / 1000.0},
              {"source", fallback ? "random-fallback" : "style-model"},
              {"fallback", fallback},
              {"top", top},
              {"note", "Hint = highest-scoring legal move according to the style model at temperature 0 (no Stockfish search). Probability is the style model's softmax share."}};
}

json GameManager::checkTimeout(const std::string& id) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto g = findLocked(id);
  return g->stateJson(util::nowMs());
}

}  // namespace app
