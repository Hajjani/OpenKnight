// Game manager: play against the style model. Stockfish supplies legal moves,
// FEN progression and optional analysis; the style model only ranks legal
// candidates. Every proposed move is validated against Stockfish's legal move
// list, with a random-legal fallback if the style model ever fails.
#pragma once

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/analysis.hpp"
#include "app/store.hpp"
#include "engine/engine_service.hpp"
#include "style/model.hpp"

namespace app {

struct GameError : std::runtime_error {
  int status;
  GameError(int s, const std::string& msg) : std::runtime_error(msg), status(s) {}
};

struct BotSettings {
  int strength = 7;         // 1..10: concentration on the style model's top choices
  double randomness = 0.6;  // 0..2: style sampling temperature
  int moveDelayMs = 350;    // 0..5000: artificial thinking delay
  int analysisDepth = 8;    // 0 = analysis off (unclassified); 1..20
  bool allowUndo = false;   // practice undo; games using it are excluded from stats
  analysis::Thresholds thresholds;
};

struct TimeControl {
  int initialSec = 0;      // 0 = unlimited
  int incrementSec = 0;    // 0..180
};

struct NewGameRequest {
  std::string modelId;
  std::string playerColor = "white";  // white | black | random
  BotSettings bot;
  TimeControl tc;
};

class GameManager {
 public:
  GameManager(engine::EngineService& engine, Store& store);
  ~GameManager();

  // All methods throw GameError on invalid requests and return API JSON.
  nlohmann::json newGame(const NewGameRequest& req);
  nlohmann::json getState(const std::string& id);
  nlohmann::json makeMove(const std::string& id, const std::string& from, const std::string& to,
                          const std::string& promotion);
  nlohmann::json undo(const std::string& id);
  nlohmann::json resign(const std::string& id, bool confirm);
  nlohmann::json offerDraw(const std::string& id);
  nlohmann::json respondDraw(const std::string& id, bool accept);
  nlohmann::json rematch(const std::string& id, bool swapColors);
  nlohmann::json hint(const std::string& id);
  nlohmann::json checkTimeout(const std::string& id);
  // Validates and normalizes settings; throws GameError(400) on bad input.
  static BotSettings validateBotSettings(const nlohmann::json& j);
  static TimeControl validateTimeControl(const nlohmann::json& j);

 private:
  struct Impl;
  std::shared_ptr<Impl> findLocked(const std::string& id);
  nlohmann::json newGameLocked(const NewGameRequest& req);

  std::recursive_mutex mu_;
  engine::EngineService& engine_;
  Store& store_;
  std::map<std::string, std::shared_ptr<Impl>> games_;
  std::deque<std::string> order_;
};

}  // namespace app
