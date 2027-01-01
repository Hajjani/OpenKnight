#include "uci_engine.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace engine {

namespace {
using Clock = std::chrono::steady_clock;

long long msUntil(Clock::time_point deadline) {
  auto now = Clock::now();
  auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
  return diff < 0 ? 0 : static_cast<long long>(diff);
}

bool writeAll(int fd, const char* data, size_t len) {
  while (len > 0) {
    ssize_t n = ::write(fd, data, len);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    data += n;
    len -= static_cast<size_t>(n);
  }
  return true;
}

bool looksLikeUciMove(const std::string& s) {
  if (s.size() != 4 && s.size() != 5) return false;
  if (s[0] < 'a' || s[0] > 'h' || s[2] < 'a' || s[2] > 'h') return false;
  if (s[1] < '1' || s[1] > '8' || s[3] < '1' || s[3] > '8') return false;
  if (s.size() == 5 && std::string("nbrq").find(s[4]) == std::string::npos) return false;
  return true;
}

int parseIntAfter(const std::string& line, const std::string& key) {
  auto pos = line.find(key);
  if (pos == std::string::npos) return 0;
  pos += key.size();
  bool neg = false;
  if (pos < line.size() && line[pos] == '-') {
    neg = true;
    ++pos;
  }
  int v = 0;
  bool any = false;
  while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
    v = v * 10 + (line[pos] - '0');
    pos++;
    any = true;
  }
  if (!any) return 0;
  return neg ? -v : v;
}
}  // namespace

UciEngine::~UciEngine() { stop(); }

bool UciEngine::start(const std::string& path, std::string* error, int hashMb) {
  std::lock_guard<std::mutex> lock(mutex_);
  stop();
  path_ = path;
  int inPipe[2], outPipe[2];
  if (::pipe(inPipe) != 0) {
    if (error) *error = "pipe() failed";
    return false;
  }
  if (::pipe(outPipe) != 0) {
    ::close(inPipe[0]);
    ::close(inPipe[1]);
    if (error) *error = "pipe() failed";
    return false;
  }
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(inPipe[0]);
    ::close(inPipe[1]);
    ::close(outPipe[0]);
    ::close(outPipe[1]);
    if (error) *error = "fork() failed";
    return false;
  }
  if (pid == 0) {
    // Child: stdin from inPipe, stdout to outPipe, stderr silenced.
    ::dup2(inPipe[0], STDIN_FILENO);
    ::dup2(outPipe[1], STDOUT_FILENO);
    int devnull = ::open("/dev/null", O_WRONLY);
    if (devnull >= 0) ::dup2(devnull, STDERR_FILENO);
    ::close(inPipe[0]);
    ::close(inPipe[1]);
    ::close(outPipe[0]);
    ::close(outPipe[1]);
    ::execl(path.c_str(), path.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(inPipe[0]);
  ::close(outPipe[1]);
  pid_ = pid;
  toEngine_ = inPipe[1];
  fromEngine_ = outPipe[0];
  readBuf_.clear();
  name_.clear();

  if (!writeLine("uci")) {
    if (error) *error = "failed to write to engine process";
    stop();
    return false;
  }
  bool gotName = false;
  auto deadline = Clock::now() + std::chrono::seconds(15);
  while (true) {
    std::string line;
    bool timedOut = false;
    if (!readLine(line, static_cast<int>(msUntil(deadline)), timedOut)) {
      if (error) *error = timedOut ? "engine handshake timed out" : "engine exited during handshake";
      stop();
      return false;
    }
    if (line.rfind("id name ", 0) == 0) {
      name_ = line.substr(8);
      gotName = true;
    }
    if (line == "uciok") break;
  }
  if (!gotName) name_ = "UCI engine";
  std::ostringstream init;
  init << "setoption name Threads value 1\n";
  if (hashMb > 0) init << "setoption name Hash value " << hashMb << "\n";
  init << "isready";
  if (!writeLine(init.str())) {
    if (error) *error = "failed to configure engine";
    stop();
    return false;
  }
  if (!waitFor("readyok", 15000, error)) {
    stop();
    return false;
  }
  return true;
}

void UciEngine::stop() {
  if (pid_ > 0) {
    if (toEngine_ >= 0) {
      const char* quit = "quit\n";
      (void)!::write(toEngine_, quit, std::strlen(quit));
    }
    // Give it a moment to exit, then kill.
    int status = 0;
    bool exited = false;
    for (int i = 0; i < 20; ++i) {
      pid_t r = ::waitpid(pid_, &status, WNOHANG);
      if (r == pid_ || r < 0) {
        exited = true;
        break;
      }
      ::usleep(10000);
    }
    if (!exited) {
      ::kill(pid_, SIGKILL);
      ::waitpid(pid_, &status, 0);
    }
  }
  if (toEngine_ >= 0) ::close(toEngine_);
  if (fromEngine_ >= 0) ::close(fromEngine_);
  toEngine_ = fromEngine_ = -1;
  pid_ = -1;
  readBuf_.clear();
}

bool UciEngine::writeLine(const std::string& line) {
  if (toEngine_ < 0) return false;
  std::string data = line;
  data.push_back('\n');
  return writeAll(toEngine_, data.data(), data.size());
}

bool UciEngine::readLine(std::string& line, int timeoutMs, bool& timedOut) {
  timedOut = false;
  auto deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
  while (true) {
    auto nl = readBuf_.find('\n');
    if (nl != std::string::npos) {
      line = readBuf_.substr(0, nl);
      readBuf_.erase(0, nl + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      return true;
    }
    if (fromEngine_ < 0) return false;
    long long remaining = msUntil(deadline);
    if (remaining <= 0) {
      timedOut = true;
      return false;
    }
    struct pollfd pfd;
    pfd.fd = fromEngine_;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int pr = ::poll(&pfd, 1, static_cast<int>(remaining));
    if (pr < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (pr == 0) {
      timedOut = true;
      return false;
    }
    char buf[4096];
    ssize_t n = ::read(fromEngine_, buf, sizeof(buf));
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      return false;
    }
    readBuf_.append(buf, static_cast<size_t>(n));
  }
}

bool UciEngine::waitFor(const std::string& token, int timeoutMs, std::string* error) {
  auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
  while (true) {
    std::string line;
    bool timedOut = false;
    if (!readLine(line, static_cast<int>(msUntil(deadline)), timedOut)) {
      if (error) *error = timedOut ? "engine timed out waiting for " + token : "engine exited unexpectedly";
      return false;
    }
    if (line == token) return true;
  }
}

Analysis UciEngine::analyze(const std::string& fen, int depth, int timeoutMs, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  Analysis result;
  if (pid_ <= 0) {
    if (error) *error = "engine is not running";
    return result;
  }
  depth = std::max(1, std::min(30, depth));
  std::string cmd = "position fen " + fen + "\ngo depth " + std::to_string(depth);
  if (!writeLine(cmd)) {
    if (error) *error = "failed to write analysis command";
    return result;
  }
  auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
  bool lastWasBounded = false;
  while (true) {
    std::string line;
    bool timedOut = false;
    if (!readLine(line, static_cast<int>(msUntil(deadline)), timedOut)) {
      if (error) *error = timedOut ? "engine analysis timed out" : "engine exited during analysis";
      stop();
      return result;
    }
    if (line.rfind("info ", 0) == 0) {
      auto scorePos = line.find(" score ");
      auto pvPos = line.find(" pv ");
      if (scorePos != std::string::npos && pvPos != std::string::npos) {
        bool bounded = line.find("lowerbound") != std::string::npos || line.find("upperbound") != std::string::npos;
        if (!bounded) {
          Analysis a;
          a.depth = parseIntAfter(line, " depth ");
          if (line.find(" score cp ") != std::string::npos) {
            a.scoreCp = parseIntAfter(line, " score cp ");
            a.mateIn = 0;
          } else if (line.find(" score mate ") != std::string::npos) {
            a.mateIn = parseIntAfter(line, " score mate ");
            a.scoreCp = a.mateIn > 0 ? 10000 : -10000;
          } else {
            continue;
          }
          a.pv = line.substr(pvPos + 4);
          a.valid = true;
          result = a;
          lastWasBounded = false;
        } else {
          lastWasBounded = true;
        }
        (void)lastWasBounded;
      }
    } else if (line.rfind("bestmove ", 0) == 0) {
      std::istringstream in(line);
      std::string bm;
      in >> bm >> result.bestMove;
      if (result.bestMove == "(none)") result.bestMove.clear();
      result.valid = result.valid && !result.bestMove.empty();
      if (!result.valid && error) *error = "engine returned no analysis";
      return result;
    }
  }
}

bool UciEngine::inspect(const std::string& fen, const std::vector<std::string>& moves, PositionInfo& out, std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (pid_ <= 0) {
    if (error) *error = "engine is not running";
    return false;
  }
  std::ostringstream cmd;
  cmd << "position fen " << fen;
  if (!moves.empty()) {
    cmd << " moves";
    for (const auto& m : moves) cmd << ' ' << m;
  }
  cmd << "\nd\ngo perft 1";
  if (!writeLine(cmd.str())) {
    if (error) *error = "failed to write rules query";
    stop();
    return false;
  }
  PositionInfo info;
  bool sawFen = false, sawNodes = false;
  auto deadline = Clock::now() + std::chrono::milliseconds(15000);
  while (true) {
    std::string line;
    bool timedOut = false;
    if (!readLine(line, static_cast<int>(msUntil(deadline)), timedOut)) {
      if (error) *error = timedOut ? "engine rules query timed out" : "engine exited during rules query";
      stop();
      return false;
    }
    if (line.rfind("Fen: ", 0) == 0) {
      info.fen = line.substr(5);
      sawFen = true;
    } else if (line.rfind("Checkers:", 0) == 0) {
      std::string rest = line.substr(9);
      size_t first = rest.find_first_not_of(" \t");
      info.inCheck = first != std::string::npos;
    } else if (line.rfind("Nodes searched:", 0) == 0) {
      sawNodes = true;
      break;
    } else {
      // Perft move lines look like "e2e4: 20" and appear after the `d` output.
      auto colon = line.find(':');
      if (colon != std::string::npos) {
        std::string mv = line.substr(0, colon);
        if (looksLikeUciMove(mv)) info.legalMoves.push_back(mv);
      }
    }
  }
  if (!sawFen || !sawNodes) {
    if (error) *error = "unexpected engine output (missing Fen or perft result)";
    return false;
  }
  // Parse halfmove/fullmove from FEN.
  {
    std::istringstream in(info.fen);
    std::string placement, side, castling, ep;
    int hm = 0, fm = 1;
    in >> placement >> side >> castling >> ep >> hm >> fm;
    info.halfmove = hm;
    info.fullmove = fm;
  }
  out = std::move(info);
  return true;
}

}  // namespace engine
