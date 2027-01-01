// openknight-server: local web application backend.
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <unistd.h>

#include "server/api.hpp"

namespace fs = std::filesystem;

namespace {

std::string envOr(const char* name, const std::string& def = "") {
  const char* v = std::getenv(name);
  return (v && *v) ? std::string(v) : def;
}

std::string exeDir() {
  std::error_code ec;
  fs::path p = fs::read_symlink("/proc/self/exe", ec);
  if (ec) return "";
  return p.parent_path().string();
}

std::string resolveRoot(const std::string& explicitRoot) {
  std::error_code absEc;
  if (!explicitRoot.empty()) {
    fs::path abs = fs::absolute(explicitRoot, absEc);
    return (absEc ? fs::path(explicitRoot) : abs).lexically_normal().string();
  }
  std::string env = envOr("OPENKNIGHT_ROOT");
  if (!env.empty()) {
    fs::path abs = fs::absolute(env, absEc);
    return (absEc ? fs::path(env) : abs).lexically_normal().string();
  }
  std::error_code ec;
  fs::path cwd = fs::current_path(ec);
  if (!ec) {
    if (fs::exists(cwd / "frontend" / "index.html", ec)) return cwd.string();
    if (fs::exists(cwd / "samples" / "sample_dataset.json", ec)) return cwd.string();
  }
  // Walk up from the executable directory (e.g. build/openknight-server -> repo root).
  fs::path exe = exeDir();
  if (!exe.empty()) {
    fs::path p = exe;
    for (int i = 0; i < 4; ++i) {
      if (fs::exists(p / "frontend" / "index.html", ec)) return p.string();
      if (!p.has_parent_path() || p.parent_path() == p) break;
      p = p.parent_path();
    }
  }
  return cwd.empty() ? std::string(".") : cwd.string();
}

void printUsage() {
  std::cout << "OpenKnight " << "0.1.0" << " - train a chess style model from Chess.com games and play against it\n\n"
            << "Usage: openknight-server [options]\n\n"
            << "Options:\n"
            << "  --host HOST         Bind address (default 127.0.0.1; env OPENKNIGHT_HOST)\n"
            << "  --port PORT         HTTP port (default 8080; env OPENKNIGHT_PORT)\n"
            << "  --data-dir DIR      Where datasets, models, checkpoints and stats are stored\n"
            << "                      (default: <root>/data; env OPENKNIGHT_DATA_DIR)\n"
            << "  --engine PATH       Stockfish executable (default: auto-discovered;\n"
            << "                      env OPENKNIGHT_ENGINE)\n"
            << "  --root DIR          OpenKnight root containing frontend/ and samples/\n"
            << "  --help              Show this help\n\n"
            << "Environment:\n"
            << "  OPENKNIGHT_CHESSCOM_BASE_URL       Override Chess.com API base (tests/mock servers)\n"
            << "  OPENKNIGHT_CHESSCOM_MIN_INTERVAL_MS Minimum delay between Chess.com requests (default 500)\n"
            << "  OPENKNIGHT_CHESSCOM_RETRY_MS       Base back-off delay on HTTP 429/503 (default 2000)\n"
            << "  OPENKNIGHT_CHESSCOM_MAX_ARCHIVES   Max monthly archives per fetch (default 60, cap 120)\n"
            << "  OPENKNIGHT_SAMPLE_DIR              Directory containing sample_dataset.json / sample_model.oknm\n";
}

}  // namespace

int main(int argc, char** argv) {
  server::ApiServer::Options opts;
  std::string explicitRoot;
  std::string portStr = envOr("OPENKNIGHT_PORT", "8080");
  if (!envOr("OPENKNIGHT_HOST").empty()) opts.host = envOr("OPENKNIGHT_HOST");
  if (!envOr("OPENKNIGHT_DATA_DIR").empty()) opts.dataDir = envOr("OPENKNIGHT_DATA_DIR");
  if (!envOr("OPENKNIGHT_ENGINE").empty()) opts.enginePath = envOr("OPENKNIGHT_ENGINE");

  bool portSet = false, hostSet = false, dataSet = false, engineSet = false;
  auto needValue = [&](int& i, const std::string& flag) -> std::string {
    if (i + 1 >= argc) {
      std::cerr << "error: " << flag << " requires a value\n";
      std::exit(2);
    }
    return argv[++i];
  };

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--help" || a == "-h") {
      printUsage();
      return 0;
    } else if (a == "--host") {
      opts.host = needValue(i, a);
      hostSet = true;
    } else if (a == "--port") {
      portStr = needValue(i, a);
      portSet = true;
    } else if (a == "--data-dir") {
      opts.dataDir = needValue(i, a);
      dataSet = true;
    } else if (a == "--engine") {
      opts.enginePath = needValue(i, a);
      engineSet = true;
    } else if (a == "--root") {
      explicitRoot = needValue(i, a);
    } else if (a.rfind("--port=", 0) == 0) {
      portStr = a.substr(7);
      portSet = true;
    } else if (a.rfind("--host=", 0) == 0) {
      opts.host = a.substr(7);
      hostSet = true;
    } else if (a.rfind("--data-dir=", 0) == 0) {
      opts.dataDir = a.substr(11);
      dataSet = true;
    } else if (a.rfind("--engine=", 0) == 0) {
      opts.enginePath = a.substr(9);
      engineSet = true;
    } else if (a.rfind("--root=", 0) == 0) {
      explicitRoot = a.substr(7);
    } else {
      std::cerr << "error: unknown option '" << a << "' (use --help)\n";
      return 2;
    }
  }
  (void)hostSet;
  (void)dataSet;
  (void)engineSet;
  (void)portSet;

  int port = std::atoi(portStr.c_str());
  if (port < 1 || port > 65535) {
    std::cerr << "error: invalid port '" << portStr << "'\n";
    return 2;
  }
  opts.port = port;
  opts.rootDir = resolveRoot(explicitRoot);
  if (opts.dataDir.empty()) opts.dataDir = (fs::path(opts.rootDir) / "data").string();
  else opts.dataDir = fs::absolute(opts.dataDir).lexically_normal().string();

  server::ApiServer api(opts);
  std::string err;
  if (!api.init(&err)) {
    std::cerr << "error: " << err << "\n";
    return 1;
  }
  if (!api.run(&err)) {
    std::cerr << "error: " << err << "\n";
    return 1;
  }
  return 0;
}
