// Minimal UCI client used to drive Stockfish (or any UCI-compatible engine).
// OpenKnight does not implement chess move generation itself: legal moves,
// FEN progression and check detection are delegated to Stockfish through UCI
// (`position ...`, `d`, `go perft 1`). Position evaluation uses `go depth N`.
// The engine runs as a separate process and is replaceable via engine path.
#pragma once

#include <cstdio>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <vector>

namespace engine {

constexpr const char* kStartFen = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

struct PositionInfo {
  std::string fen;
  std::vector<std::string> legalMoves;  // UCI, e.g. "e2e4", "a7a8q"
  bool inCheck = false;
  int halfmove = 0;
  int fullmove = 1;
};

struct Analysis {
  bool valid = false;
  std::string bestMove;
  int scoreCp = 0;   // centipawns from the side-to-move perspective
  int mateIn = 0;    // >0: side to move mates in N; <0: side to move is mated in N
  int depth = 0;
  std::string pv;    // principal variation (UCI moves)
};

class UciEngine {
 public:
  UciEngine() = default;
  ~UciEngine();
  UciEngine(const UciEngine&) = delete;
  UciEngine& operator=(const UciEngine&) = delete;

  // Starts the process and performs the UCI handshake.
  bool start(const std::string& path, std::string* error, int hashMb = 16);
  void stop();
  bool isRunning() const { return pid_ > 0; }
  const std::string& name() const { return name_; }
  const std::string& path() const { return path_; }

  // Position evaluation at fixed depth (blocking, with timeout).
  Analysis analyze(const std::string& fen, int depth, int timeoutMs, std::string* error);

  // Rules query: set position `fen [moves...]`, read the board (`d`) and the
  // list of legal moves (`go perft 1`). This is the single source of truth for
  // legality in OpenKnight.
  bool inspect(const std::string& fen, const std::vector<std::string>& moves, PositionInfo& out, std::string* error);

 private:
  bool writeLine(const std::string& line);
  // Reads one line (without newline) or returns false on timeout/EOF.
  bool readLine(std::string& line, int timeoutMs, bool& timedOut);
  bool waitFor(const std::string& token, int timeoutMs, std::string* error);

  pid_t pid_ = -1;
  int toEngine_ = -1;
  int fromEngine_ = -1;
  std::string readBuf_;
  std::string name_;
  std::string path_;
  std::mutex mutex_;
};

}  // namespace engine
