#include "engine/engine_service.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace engine {

namespace fs = std::filesystem;

EngineService::~EngineService() { shutdown(); }

std::string EngineService::discoverPath(const std::string& explicitPath, const std::string& rootDir) const {
  if (!explicitPath.empty()) return explicitPath;
  if (const char* env = std::getenv("OPENKNIGHT_ENGINE")) {
    if (*env) return env;
  }
  std::vector<std::string> candidates;
  if (!rootDir.empty()) {
    candidates.push_back((fs::path(rootDir) / ".engines" / "stockfish").string());
    candidates.push_back((fs::path(rootDir) / "engines" / "stockfish").string());
    candidates.push_back((fs::path(rootDir) / "third_party" / "stockfish" / "stockfish").string());
  }
  candidates.push_back("./.engines/stockfish");
  candidates.push_back("./engines/stockfish");
  candidates.push_back("/usr/games/stockfish");
  candidates.push_back("/usr/bin/stockfish");
  candidates.push_back("/usr/local/bin/stockfish");
  std::error_code ec;
  for (const auto& c : candidates) {
    if (fs::is_regular_file(c, ec)) return fs::absolute(c, ec).string();
  }
  if (const char* pathEnv = std::getenv("PATH")) {
    std::string paths = pathEnv;
    size_t start = 0;
    while (start <= paths.size()) {
      size_t colon = paths.find(':', start);
      std::string dir = paths.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
      if (!dir.empty()) {
        std::string cand = (fs::path(dir) / "stockfish").string();
        if (fs::is_regular_file(cand, ec)) return cand;
      }
      if (colon == std::string::npos) break;
      start = colon + 1;
    }
  }
  return "";
}

bool EngineService::startAllLocked(const std::string& path, std::string* error) {
  std::string err;
  if (!rules_.start(path, &err, 16)) {
    {
      std::lock_guard<std::mutex> lock(stateMu_);
      available_ = false;
      lastError_ = "Could not start Stockfish at '" + path + "': " + err;
      path_ = path;
    }
    if (error) *error = lastError_;
    return false;
  }
  std::string err2;
  bool analysisOk = analysis_.start(path, &err2, 128);
  {
    std::lock_guard<std::mutex> lock(stateMu_);
    available_ = true;
    path_ = path;
    name_ = rules_.name();
    lastError_ = analysisOk ? "" : "Analysis engine failed to start: " + err2;
  }
  return true;
}

bool EngineService::init(const std::string& explicitPath, const std::string& rootDir, std::string* error) {
  std::lock_guard<std::mutex> rulesLock(rulesMu_);
  std::lock_guard<std::mutex> analysisLock(analysisMu_);
  std::string path = discoverPath(explicitPath, rootDir);
  if (path.empty()) {
    std::lock_guard<std::mutex> lock(stateMu_);
    available_ = false;
    path_.clear();
    lastError_ = "Stockfish not found. Install Stockfish or run scripts/fetch_engine.sh, then set OPENKNIGHT_ENGINE=/path/to/stockfish.";
    if (error) *error = lastError_;
    return false;
  }
  if (!startAllLocked(path, error)) return false;
  return true;
}

bool EngineService::configure(const std::string& path, std::string* error) {
  if (path.empty()) {
    if (error) *error = "engine path must not be empty";
    return false;
  }
  std::lock_guard<std::mutex> rulesLock(rulesMu_);
  std::lock_guard<std::mutex> analysisLock(analysisMu_);
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    if (error) *error = "engine executable not found: " + path;
    return false;
  }
  return startAllLocked(path, error);
}

void EngineService::shutdown() {
  std::lock_guard<std::mutex> rulesLock(rulesMu_);
  std::lock_guard<std::mutex> analysisLock(analysisMu_);
  rules_.stop();
  analysis_.stop();
  std::lock_guard<std::mutex> lock(stateMu_);
  available_ = false;
}

bool EngineService::available() const {
  std::lock_guard<std::mutex> lock(stateMu_);
  return available_;
}

std::string EngineService::name() const {
  std::lock_guard<std::mutex> lock(stateMu_);
  return name_;
}

std::string EngineService::path() const {
  std::lock_guard<std::mutex> lock(stateMu_);
  return path_;
}

std::string EngineService::lastError() const {
  std::lock_guard<std::mutex> lock(stateMu_);
  return lastError_;
}

bool EngineService::inspect(const std::string& fen, const std::vector<std::string>& moves, PositionInfo& out,
                            std::string* error) {
  std::lock_guard<std::mutex> lock(rulesMu_);
  std::string pathCopy;
  {
    std::lock_guard<std::mutex> slock(stateMu_);
    if (!available_) {
      if (error) *error = lastError_.empty() ? "Stockfish engine is not available" : lastError_;
      return false;
    }
    pathCopy = path_;
  }
  std::string err;
  if (!rules_.inspect(fen, moves, out, &err)) {
    // One restart attempt if the processes died or timed out.
    std::string startErr;
    if (!rules_.start(pathCopy, &startErr, 16)) {
      {
        std::lock_guard<std::mutex> slock(stateMu_);
        available_ = false;
        lastError_ = "Stockfish restarted failed: " + startErr;
      }
      if (error) *error = "Stockfish rules query failed (" + err + "); restart failed: " + startErr;
      return false;
    }
    if (!rules_.inspect(fen, moves, out, &err)) {
      if (error) *error = "Stockfish rules query failed: " + err;
      return false;
    }
  }
  return true;
}

Analysis EngineService::analyze(const std::string& fen, int depth, std::string* error) {
  std::lock_guard<std::mutex> lock(analysisMu_);
  std::string pathCopy;
  {
    std::lock_guard<std::mutex> slock(stateMu_);
    if (!available_) {
      if (error) *error = lastError_.empty() ? "Stockfish engine is not available" : lastError_;
      return Analysis{};
    }
    pathCopy = path_;
  }
  if (!analysis_.isRunning()) {
    std::string restartErr;
    if (!analysis_.start(pathCopy, &restartErr, 128)) {
      if (error) *error = "analysis engine is not running and could not be restarted: " + restartErr;
      return Analysis{};
    }
  }
  std::string err;
  Analysis a = analysis_.analyze(fen, depth, 60000, &err);
  if (error && !err.empty()) *error = err;
  return a;
}

}  // namespace engine
