// Owns two Stockfish processes: one dedicated to rules queries (legal moves,
// FEN progression, check detection) and one dedicated to optional analysis
// (`go depth N`). Both are replaceable via OPENKNIGHT_ENGINE / configure().
#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "engine/uci_engine.hpp"

namespace engine {

class EngineService {
 public:
  EngineService() = default;
  ~EngineService();

  // Discovers Stockfish (explicit path, env OPENKNIGHT_ENGINE, project-local
  // locations, PATH) and starts the engines. Returns false if unavailable.
  bool init(const std::string& explicitPath, const std::string& rootDir, std::string* error);
  bool configure(const std::string& path, std::string* error);
  void shutdown();

  bool available() const;
  std::string name() const;
  std::string path() const;
  std::string lastError() const;

  // Rules query via the dedicated rules engine (restarts it if it died).
  bool inspect(const std::string& fen, const std::vector<std::string>& moves, PositionInfo& out, std::string* error);
  // Position analysis at fixed depth via the analysis engine.
  Analysis analyze(const std::string& fen, int depth, std::string* error);

  std::string discoverPath(const std::string& explicitPath, const std::string& rootDir) const;

 private:
  bool startAllLocked(const std::string& path, std::string* error);

  mutable std::mutex stateMu_;
  std::mutex rulesMu_;
  std::mutex analysisMu_;
  UciEngine rules_;
  UciEngine analysis_;
  std::string path_;
  std::string name_;
  std::string lastError_;
  bool available_ = false;
};

}  // namespace engine
