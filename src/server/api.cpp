#include "server/api.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>

#include "engine/rules.hpp"
#include "util/util.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace server {

namespace {

constexpr const char* kVersion = "0.1.0";
constexpr size_t kMaxTokenBytes = style::kMaxCheckpointBytes;  // 64 MB import limit (models are smaller)
constexpr int kSmallSampleThreshold = 20;
constexpr int64_t kTokenTtlMs = 15 * 60 * 1000;

void setError(httplib::Response& res, int status, const std::string& message, const json& extra = json::object()) {
  json j = extra.is_object() ? extra : json::object();
  j["error"] = message;
  res.status = status;
  res.set_content(j.dump(), "application/json; charset=utf-8");
}

void setJson(httplib::Response& res, const json& j, int status = 200) {
  res.status = status;
  res.set_content(j.dump(), "application/json; charset=utf-8");
}

bool parseJsonBody(const httplib::Request& req, json& out, std::string& err) {
  if (req.body.empty()) {
    out = json::object();
    return true;
  }
  try {
    out = json::parse(req.body);
  } catch (...) {
    err = "Request body is not valid JSON.";
    return false;
  }
  if (!out.is_object()) {
    err = "Request body must be a JSON object.";
    return false;
  }
  return true;
}

std::string trim(std::string s) {
  auto notSpace = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
  s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
  return s;
}

std::string hex64(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return buf;
}

double round4(double v) { return std::round(v * 10000.0) / 10000.0; }

bool readWholeFile(const std::string& path, size_t maxBytes, std::string& out, std::string* error) {
  std::error_code ec;
  auto sz = fs::file_size(path, ec);
  if (ec) {
    if (error) *error = "cannot read file: " + path;
    return false;
  }
  if (sz > maxBytes) {
    if (error) *error = "file exceeds the allowed size limit (" + std::to_string(sz) + " bytes)";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open file: " + path;
    return false;
  }
  out.resize(static_cast<size_t>(sz));
  if (sz > 0) in.read(&out[0], static_cast<std::streamsize>(sz));
  if (!in && sz > 0) {
    if (error) *error = "failed to read file: " + path;
    return false;
  }
  return true;
}

json trainCfgJson(const style::TrainConfig& c) {
  return json{{"epochs", c.epochs},           {"hidden", c.hidden},       {"learningRate", c.learningRate},
              {"batchSize", c.batchSize},     {"l2", c.l2},               {"valSplit", c.valSplit},
              {"seed", c.seed},               {"checkpointEveryEpochs", c.checkpointEveryEpochs}};
}

json previewGameJson(const data::GameRecord& g) {
  std::string preview = g.pgn.size() > 200 ? g.pgn.substr(0, 200) + "..." : g.pgn;
  return json{{"uuid", g.uuid},           {"url", g.url},           {"white", g.white},
              {"black", g.black},         {"playerColor", g.playerColor},
              {"playerResult", g.playerResult}, {"result", g.result}, {"timeClass", g.timeClass},
              {"timeControl", g.timeControl}, {"rated", g.rated},    {"endedAt", g.endedAt},
              {"playerRating", g.playerRating}, {"opponentRating", g.opponentRating},
              {"opponent", g.opponent},   {"eco", g.eco},           {"moves", rules::tokenizePgnMoves(g.pgn).size()},
              {"pgnPreview", preview}};
}

void finalizeGroup(json& g) {
  int n = g.value("n", 0);
  int w = g.value("wins", 0), d = g.value("draws", 0), l = g.value("losses", 0);
  g["winRate"] = n ? round4(static_cast<double>(w) / n) : 0.0;
  g["drawRate"] = n ? round4(static_cast<double>(d) / n) : 0.0;
  g["lossRate"] = n ? round4(static_cast<double>(l) / n) : 0.0;
  g["smallSample"] = n < kSmallSampleThreshold;
  g["warning"] = n < kSmallSampleThreshold
                     ? "Small sample (n=" + std::to_string(n) + "): win/draw/loss rates are unreliable; play more games."
                     : "";
}

void bumpResult(json& g, const std::string& botResult) {
  g["n"] = g.value("n", 0) + 1;
  if (botResult == "win") g["wins"] = g.value("wins", 0) + 1;
  else if (botResult == "loss") g["losses"] = g.value("losses", 0) + 1;
  else g["draws"] = g.value("draws", 0) + 1;
}

}  // namespace

// ---------------------------------------------------------------------------
// Construction / init
// ---------------------------------------------------------------------------
ApiServer::ApiServer(Options opts) : opts_(std::move(opts)) {}

ApiServer::~ApiServer() {
  if (jobs_) {
    for (auto& j : jobs_->list()) {
      if (j->state == "running") j->cancelFlag->store(true);
    }
  }
  std::vector<std::thread> toJoin;
  {
    std::lock_guard<std::mutex> lock(threadsMu_);
    toJoin.swap(threads_);
  }
  for (auto& t : toJoin) {
    if (t.joinable()) t.join();
  }
}

bool ApiServer::init(std::string* error) {
  rootDir_ = opts_.rootDir.empty() ? fs::current_path().string() : opts_.rootDir;
  dataDir_ = opts_.dataDir.empty() ? (fs::path(rootDir_) / "data").string() : opts_.dataDir;
  frontendDir_ = (fs::path(rootDir_) / "frontend").string();
  if (const char* env = std::getenv("OPENKNIGHT_SAMPLE_DIR")) {
    if (*env) samplesDir_ = env;
  }
  if (samplesDir_.empty()) samplesDir_ = (fs::path(rootDir_) / "samples").string();

  maxArchives_ = opts_.maxArchives;
  if (const char* env = std::getenv("OPENKNIGHT_CHESSCOM_MAX_ARCHIVES")) {
    int v = std::atoi(env);
    if (v >= 1 && v <= 120) maxArchives_ = v;
  }
  maxArchives_ = std::max(1, std::min(maxArchives_, 120));

  store_ = std::make_unique<app::Store>(dataDir_, rootDir_);
  if (!store_->init(error)) return false;

  engine_ = std::make_unique<engine::EngineService>();
  std::string engineErr;
  if (!engine_->init(opts_.enginePath, rootDir_, &engineErr)) {
    // Not fatal: the web UI still starts and shows how to install/configure Stockfish.
    std::cerr << "[engine] " << engineErr << "\n";
  }

  // Load models from disk; if none exist, seed the bundled sample model so a
  // fresh install can play immediately.
  store_->loadModelsFromDisk();
  if (store_->listModels().empty()) {
    std::string sampleModelPath = samplePath("sample_model.oknm");
    std::string bytes, err;
    if (fs::exists(sampleModelPath) && readWholeFile(sampleModelPath, style::kMaxModelBytes, bytes, &err)) {
      style::StyleModel model;
      if (style::deserializeModel(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), model, &err)) {
        std::string id;
        if (store_->addModel(model, id, &err)) {
          std::cerr << "[store] seeded sample model " << id << " from " << sampleModelPath << "\n";
        }
      } else {
        std::cerr << "[store] sample model could not be loaded: " << err << "\n";
      }
    }
  }

  games_ = std::make_unique<app::GameManager>(*engine_, *store_);
  jobs_ = std::make_unique<JobManager>();

  std::string baseUrl = opts_.chesscomBaseUrl;
  if (const char* env = std::getenv("OPENKNIGHT_CHESSCOM_BASE_URL")) {
    if (*env) baseUrl = env;
  }
  int minInterval = opts_.chesscomMinIntervalMs;
  if (const char* env = std::getenv("OPENKNIGHT_CHESSCOM_MIN_INTERVAL_MS")) {
    int v = std::atoi(env);
    if (v >= 0) minInterval = v;
  }
  int retryBase = opts_.chesscomRetryBaseMs;
  if (const char* env = std::getenv("OPENKNIGHT_CHESSCOM_RETRY_MS")) {
    int v = std::atoi(env);
    if (v >= 0) retryBase = v;
  }
  const std::string ua = "OpenKnight/0.1 (local supervised imitation-learning app; public Chess.com API)";
  chesscom_ = std::make_unique<chesscom::Client>(baseUrl, minInterval, retryBase, ua, data::kMaxFetchResponseBytes);
  return true;
}

int ApiServer::run(std::string* error) {
  httplib::Server svr;
  svr.set_payload_max_length(style::kMaxCheckpointBytes + 4096);
  registerRoutes(svr);
  if (fs::exists(frontendDir_)) {
    // Revalidate frontend assets so an upgraded local build is picked up on refresh.
    svr.set_mount_point("/", frontendDir_.c_str(), {{"Cache-Control", "no-cache"}});
  }
  if (!svr.bind_to_port(opts_.host.c_str(), opts_.port)) {
    if (error) {
      *error = "Could not bind to " + opts_.host + ":" + std::to_string(opts_.port) +
               " (is another process using the port?)";
    }
    return 1;
  }
  std::cout << "OpenKnight " << kVersion << " listening on http://" << opts_.host << ":" << opts_.port
            << " (data: " << dataDir_ << ")\n";
  std::cout.flush();
  svr.listen_after_bind();
  svr.stop();
  return 0;
}

void ApiServer::launch(std::function<void()> fn) {
  std::lock_guard<std::mutex> lock(threadsMu_);
  threads_.emplace_back([fn = std::move(fn)]() mutable {
    try {
      fn();
    } catch (const std::exception& e) {
      std::cerr << "[job] unhandled exception: " << e.what() << "\n";
    } catch (...) {
      std::cerr << "[job] unhandled exception\n";
    }
  });
}

std::string ApiServer::samplePath(const std::string& fileName) const {
  return (fs::path(samplesDir_) / fileName).string();
}

bool ApiServer::loadSampleDataset(data::Dataset& out, std::string* error) const {
  std::string path = samplePath("sample_dataset.json");
  std::string text, err;
  if (!fs::exists(path)) {
    if (error) *error = "Sample dataset not found at " + path;
    return false;
  }
  if (!readWholeFile(path, data::kMaxDatasetBytes, text, &err)) {
    if (error) *error = err;
    return false;
  }
  json j;
  try {
    j = json::parse(text);
  } catch (...) {
    if (error) *error = "Sample dataset is not valid JSON";
    return false;
  }
  if (!data::datasetFromJson(j, out, &err)) {
    if (error) *error = "Sample dataset validation failed: " + err;
    return false;
  }
  if (out.source.empty() || out.source == "import") out.source = "sample";
  if (out.player.empty()) out.player = "SamplePlayer";
  return true;
}

void ApiServer::pruneTokensLocked() {
  int64_t now = util::nowMs();
  for (auto it = tokens_.begin(); it != tokens_.end();) {
    if (now - it->second.createdAtMs > kTokenTtlMs) it = tokens_.erase(it);
    else ++it;
  }
  while (tokens_.size() > 32) tokens_.erase(tokens_.begin());
}

json ApiServer::engineJson() const {
  return json{{"available", engine_->available()},
              {"name", engine_->name()},
              {"path", engine_->path()},
              {"error", engine_->lastError()},
              {"envVar", "OPENKNIGHT_ENGINE"},
              {"note", "Stockfish supplies legal moves, FEN progression and optional analysis. The style model only ranks legal moves."}};
}

json ApiServer::modelInfoJson(const std::string& id, const style::StyleModel& m, const std::string& checksum,
                              size_t sizeBytes) const {
  json filters = json::object();
  try {
    if (!m.meta.filtersJson.empty()) filters = json::parse(m.meta.filtersJson);
  } catch (...) {
    filters = json::object();
  }
  json trainingSettings = json::object();
  try {
    if (!m.meta.trainingSettingsJson.empty()) trainingSettings = json::parse(m.meta.trainingSettingsJson);
  } catch (...) {
    trainingSettings = json::object();
  }
  json j{{"id", id},
         {"formatVersion", 1},
         {"name", m.meta.name},
         {"player", m.meta.player},
         {"createdAt", m.meta.createdAt},
         {"architecture", m.meta.architecture},
         {"featureSpec", m.meta.featureSpec},
         {"inputDim", m.meta.inputDim},
         {"hidden", m.meta.hidden},
         {"paramCount", m.paramCount()},
         {"trainingGames", m.meta.trainingGames},
         {"trainingExamples", m.meta.trainingExamples},
         {"epochs", m.meta.epochs},
         {"trainLoss", round4(m.meta.trainLoss)},
         {"valLoss", round4(m.meta.valLoss)},
         {"trainAccuracy", round4(m.meta.trainAccuracy)},
         {"valAccuracy", round4(m.meta.valAccuracy)},
         {"datasetName", m.meta.datasetName},
         {"datasetSource", m.meta.datasetSource},
         {"filters", filters},
         {"trainingSettings", trainingSettings},
         {"notes", m.meta.notes},
         {"checksum", checksum},
         {"sizeBytes", sizeBytes}};
  return j;
}

json ApiServer::findModelInfoJson(const std::string& id) {
  for (const auto& info : store_->listModels()) {
    if (info.id == id) return modelInfoJson(info.id, info.model, info.checksum, info.sizeBytes);
  }
  return nullptr;
}

json ApiServer::datasetSummaryJson(const std::string& fetchId, const data::Dataset& ds, bool isSample,
                                   const json& extra) const {
  json j{{"fetchId", fetchId},
         {"name", ds.name},
         {"player", ds.player},
         {"source", ds.source},
         {"exportedAt", ds.exportedAt},
         {"isSample", isSample},
         {"gameCount", static_cast<int>(ds.games.size())},
         {"dateRange", {{"from", ds.dateFrom}, {"to", ds.dateTo}}},
         {"filters", ds.filters},
         {"skipped", ds.skipped},
         {"skipReasons", ds.skipReasons}};
  json games = json::array();
  const size_t limit = std::min<size_t>(ds.games.size(), 50);
  for (size_t i = 0; i < limit; ++i) games.push_back(previewGameJson(ds.games[i]));
  j["gamesPreview"] = games;
  j["previewLimited"] = ds.games.size() > limit;
  if (extra.is_object()) {
    for (auto it = extra.begin(); it != extra.end(); ++it) j[it.key()] = it.value();
  }
  return j;
}

json ApiServer::datasetPreviewJson(const std::string& id, const data::Dataset& ds) const {
  json j{{"id", id},
         {"name", ds.name},
         {"player", ds.player},
         {"source", ds.source},
         {"exportedAt", ds.exportedAt},
         {"gameCount", static_cast<int>(ds.games.size())},
         {"dateRange", {{"from", ds.dateFrom}, {"to", ds.dateTo}}},
         {"filters", ds.filters},
         {"skipped", ds.skipped},
         {"skipReasons", ds.skipReasons}};
  json games = json::array();
  const size_t limit = std::min<size_t>(ds.games.size(), 100);
  for (size_t i = 0; i < limit; ++i) games.push_back(previewGameJson(ds.games[i]));
  j["games"] = games;
  j["previewLimited"] = ds.games.size() > limit;
  return j;
}

// ---------------------------------------------------------------------------
// Route registration
// ---------------------------------------------------------------------------
void ApiServer::registerRoutes(httplib::Server& svr) {
  svr.Get("/api/info", [this](const httplib::Request& r, httplib::Response& s) { handleInfo(r, s); });
  svr.Post("/api/engine/configure", [this](const httplib::Request& r, httplib::Response& s) { handleEngineConfigure(r, s); });
  svr.Get("/api/chesscom/lookup", [this](const httplib::Request& r, httplib::Response& s) { handleLookup(r, s); });
  svr.Post("/api/chesscom/fetch", [this](const httplib::Request& r, httplib::Response& s) { handleFetch(r, s); });
  svr.Post("/api/sample/load", [this](const httplib::Request& r, httplib::Response& s) { handleSampleLoad(r, s); });

  svr.Get("/api/jobs", [this](const httplib::Request& r, httplib::Response& s) { handleJobs(r, s); });
  svr.Get(R"(/api/jobs/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleJobGet(r, s); });
  svr.Post(R"(/api/jobs/([A-Za-z0-9_-]+)/cancel)", [this](const httplib::Request& r, httplib::Response& s) { handleJobCancel(r, s); });

  svr.Get(R"(/api/fetched/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleFetchedGet(r, s); });
  svr.Delete(R"(/api/fetched/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleFetchedDelete(r, s); });

  // Specific dataset routes registered before the generic id routes.
  svr.Post("/api/datasets/save", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetSave(r, s); });
  svr.Post("/api/datasets/import/inspect", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetImportInspect(r, s); });
  svr.Post("/api/datasets/import", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetImport(r, s); });
  svr.Get("/api/datasets", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetsList(r, s); });
  svr.Get(R"(/api/datasets/([A-Za-z0-9_-]+)/export)", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetExport(r, s); });
  svr.Get(R"(/api/datasets/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetGet(r, s); });
  svr.Delete(R"(/api/datasets/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleDatasetDelete(r, s); });

  svr.Post("/api/training/start", [this](const httplib::Request& r, httplib::Response& s) { handleTrainingStart(r, s); });
  svr.Get("/api/training/history", [this](const httplib::Request& r, httplib::Response& s) { handleTrainingHistory(r, s); });

  svr.Post("/api/models/import/inspect", [this](const httplib::Request& r, httplib::Response& s) { handleModelInspect(r, s); });
  svr.Post("/api/models/import", [this](const httplib::Request& r, httplib::Response& s) { handleModelImport(r, s); });
  svr.Get("/api/models", [this](const httplib::Request& r, httplib::Response& s) { handleModelsList(r, s); });
  svr.Get(R"(/api/models/([A-Za-z0-9_-]+)/export)", [this](const httplib::Request& r, httplib::Response& s) { handleModelExport(r, s); });
  svr.Get(R"(/api/models/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleModelGet(r, s); });
  svr.Delete(R"(/api/models/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleModelDelete(r, s); });

  svr.Post("/api/checkpoints/import/inspect", [this](const httplib::Request& r, httplib::Response& s) { handleCheckpointInspect(r, s); });
  svr.Post("/api/checkpoints/import", [this](const httplib::Request& r, httplib::Response& s) { handleCheckpointImport(r, s); });
  svr.Get("/api/checkpoints", [this](const httplib::Request& r, httplib::Response& s) { handleCheckpointsList(r, s); });
  svr.Get(R"(/api/checkpoints/([A-Za-z0-9_-]+)/export)", [this](const httplib::Request& r, httplib::Response& s) { handleCheckpointExport(r, s); });
  svr.Get(R"(/api/checkpoints/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleCheckpointGet(r, s); });
  svr.Delete(R"(/api/checkpoints/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleCheckpointDelete(r, s); });

  svr.Post("/api/game/new", [this](const httplib::Request& r, httplib::Response& s) { handleGameNew(r, s); });
  svr.Get(R"(/api/game/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleGameGet(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/move)", [this](const httplib::Request& r, httplib::Response& s) { handleGameMove(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/undo)", [this](const httplib::Request& r, httplib::Response& s) { handleGameUndo(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/resign)", [this](const httplib::Request& r, httplib::Response& s) { handleGameResign(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/draw)", [this](const httplib::Request& r, httplib::Response& s) { handleGameDraw(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/rematch)", [this](const httplib::Request& r, httplib::Response& s) { handleGameRematch(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/hint)", [this](const httplib::Request& r, httplib::Response& s) { handleGameHint(r, s); });
  svr.Post(R"(/api/game/([A-Za-z0-9_-]+)/timeout)", [this](const httplib::Request& r, httplib::Response& s) { handleGameTimeout(r, s); });

  svr.Get("/api/stats", [this](const httplib::Request& r, httplib::Response& s) { handleStats(r, s); });
  svr.Get(R"(/api/stats/games/([A-Za-z0-9_-]+))", [this](const httplib::Request& r, httplib::Response& s) { handleStatsGame(r, s); });

  // Friendly JSON 404 for unknown API paths (static files fall through to httplib).
  svr.set_error_handler([](const httplib::Request& req, httplib::Response& res) {
    if (req.path.rfind("/api/", 0) == 0 && res.body.empty()) {
      if (res.status == 404) setError(res, 404, "API endpoint not found: " + req.method + " " + req.path);
      else if (res.status == 413) setError(res, 413, "Request body is too large (maximum 64 MB).");
    }
  });
}

// ---------------------------------------------------------------------------
// Info / engine / Chess.com
// ---------------------------------------------------------------------------
void ApiServer::handleInfo(const httplib::Request&, httplib::Response& res) {
  json sampleDs = json{{"available", fs::exists(samplePath("sample_dataset.json"))},
                       {"path", samplePath("sample_dataset.json")}};
  if (sampleDs["available"].get<bool>()) {
    std::error_code ec;
    sampleDs["sizeBytes"] = fs::file_size(samplePath("sample_dataset.json"), ec);
    data::Dataset ds;
    std::string err;
    if (loadSampleDataset(ds, &err)) {
      sampleDs["name"] = ds.name;
      sampleDs["player"] = ds.player;
      sampleDs["games"] = ds.games.size();
    }
  }
  json j{{"app", "OpenKnight"},
         {"version", kVersion},
         {"dataDir", dataDir_},
         {"rootDir", rootDir_},
         {"engine", engineJson()},
         {"sample", sampleDs},
         {"chesscom", {{"baseUrl", chesscom_->baseUrl()}, {"minIntervalMs", chesscom_->minIntervalMs()}, {"maxArchives", maxArchives_}}},
         {"limits", {{"maxDatasetBytes", data::kMaxDatasetBytes},
                     {"maxDatasetGames", data::kMaxDatasetGames},
                     {"maxModelBytes", style::kMaxModelBytes},
                     {"maxCheckpointBytes", style::kMaxCheckpointBytes},
                     {"maxTrainingExamples", style::kMaxTrainingExamples},
                     {"maxHidden", style::kMaxHidden},
                     {"maxArchivesPerFetch", maxArchives_}}},
         {"model", {{"architecture", "mlp-ranking-softmax"},
                    {"training", "supervised imitation learning (conditional softmax over legal moves)"},
                    {"featureSpec", "openknight-move-features-v1"},
                    {"inputDim", style::kFeatureDim},
                    {"formatVersion", 1}}}};
  setJson(res, j);
}

void ApiServer::handleEngineConfigure(const httplib::Request& req, httplib::Response& res) {
  json body;
  std::string err;
  if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
  if (!body.contains("path") || !body["path"].is_string()) return setError(res, 400, "path is required");
  std::string path = trim(body["path"].get<std::string>());
  std::string cerr;
  if (!engine_->configure(path, &cerr)) return setError(res, 400, cerr);
  setJson(res, json{{"engine", engineJson()}, {"message", "Engine configured: " + engine_->name()}});
}

void ApiServer::handleLookup(const httplib::Request& req, httplib::Response& res) {
  std::string username = trim(req.get_param_value("username"));
  if (!data::validUsername(username)) {
    return setError(res, 400, "Invalid Chess.com username (letters, digits, '_' and '-' only, max 50 characters).");
  }
  chesscom::LookupResult out;
  std::string err;
  if (!chesscom::lookup(*chesscom_, username, out, &err)) {
    int status = err.find("not found") != std::string::npos ? 404 : (err.find("rate limit") != std::string::npos ? 429 : 502);
    return setError(res, status, err);
  }
  json archives = json::array();
  for (const auto& a : out.archives) archives.push_back(a.yearMonth);
  json j{{"username", out.username},
         {"displayName", out.displayName},
         {"profileUrl", out.profileUrl},
         {"avatar", out.avatar},
         {"country", out.country},
         {"joined", out.joined},
         {"followers", out.followers},
         {"archiveCount", out.archiveCount},
         {"firstArchive", out.firstArchive},
         {"lastArchive", out.lastArchive},
         {"dateRange", {{"from", out.firstArchive}, {"to", out.lastArchive}}},
         {"archives", archives},
         {"availabilityNote", "Chess.com exposes public games as monthly archives. " + std::to_string(out.archiveCount) +
                                  " monthly archive(s) are listed between " + (out.firstArchive.empty() ? "n/a" : out.firstArchive) +
                                  " and " + (out.lastArchive.empty() ? "n/a" : out.lastArchive) +
                                  ". Exact game counts are only known after downloading the selected months with your filters. No games have been downloaded yet."},
         {"source", "Chess.com public API (api.chess.com/pub)"}};
  setJson(res, j);
}

void ApiServer::handleFetch(const httplib::Request& req, httplib::Response& res) {
  json body;
  std::string err;
  if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
  std::string username = trim(body.value("username", std::string("")));
  if (!data::validUsername(username)) {
    return setError(res, 400, "Invalid Chess.com username (letters, digits, '_' and '-' only, max 50 characters).");
  }
  if (!body.contains("consent") || !body["consent"].is_boolean() || !body["consent"].get<bool>()) {
    return setError(res, 400,
                    "Explicit consent is required before downloading public games. Confirm that you understand the data use and send consent: true.");
  }
  data::Filters filters;
  if (body.contains("filters")) {
    if (!body["filters"].is_object()) return setError(res, 400, "filters must be an object");
    filters = data::filtersFromJson(body["filters"]);
  }
  std::string ferr = data::validateFilters(filters);
  if (!ferr.empty()) return setError(res, 400, ferr);
  if (!engine_->available()) {
    return setError(res, 503, "Stockfish is not available, so downloaded PGNs cannot be validated. " + engine_->lastError());
  }
  {
    std::lock_guard<std::mutex> lock(fetchedMu_);
    // Keep the temporary-store bounded: drop entries older than 2 hours beyond 20 entries.
    while (fetched_.size() > 24) fetched_.erase(fetched_.begin());
  }
  auto job = jobs_->create("fetch");
  jobs_->patch(job->id, {{"username", data::lowercase(username)}, {"archivesTotal", 0}, {"archivesProcessed", 0},
                         {"matched", 0}, {"skipped", 0}, {"rawGames", 0}});
  std::string jobId = job->id;
  launch([this, job, username, filters]() { runFetchJob(job, username, filters); });
  setJson(res, json{{"jobId", jobId}, {"state", "running"}}, 202);
}

void ApiServer::handleSampleLoad(const httplib::Request&, httplib::Response& res) {
  auto job = jobs_->create("sample");
  std::string jobId = job->id;
  launch([this, job]() { runSampleJob(job); });
  setJson(res, json{{"jobId", jobId}, {"state", "running"}}, 202);
}

void ApiServer::runSampleJob(std::shared_ptr<Job> job) {
  const std::string jobId = job->id;
  jobs_->patch(jobId, {{"phase", "loading"}, {"message", "Loading bundled sample dataset..."}, {"progress", 50}});
  data::Dataset ds;
  std::string err;
  if (!loadSampleDataset(ds, &err)) {
    jobs_->finish(jobId, "failed", json{{"error", err}}, err);
    return;
  }
  ds.source = "sample";
  if (ds.exportedAt.empty()) ds.exportedAt = util::nowIso8601();
  std::string fetchId = "ft_" + util::randomHex(8);
  json extra = {{"isSample", true}, {"archivesTotal", 0}, {"archivesProcessed", 0}, {"matched", ds.games.size()},
                {"truncated", false}, {"validationErrors", json::array()},
                {"note", "Bundled synthetic sample dataset. No Chess.com lookup or network request was made."}};
  json summary = datasetSummaryJson(fetchId, ds, true, extra);
  {
    std::lock_guard<std::mutex> lock(fetchedMu_);
    fetched_[fetchId] = FetchedEntry{std::move(ds), summary, util::nowMs()};
  }
  jobs_->patch(jobId, {{"progress", 100}});
  jobs_->finish(jobId, "completed", summary, "Sample dataset loaded (" + std::to_string(summary.value("gameCount", 0)) + " games).");
}

void ApiServer::runFetchJob(std::shared_ptr<Job> job, std::string username, data::Filters filters) {
  const std::string jobId = job->id;
  auto cancelled = [job]() { return job->cancelFlag->load(); };
  chesscom::FetchCallbacks cb;
  cb.cancelled = cancelled;
  cb.onProgress = [this, jobId](int done, int total, int64_t matched) {
    double frac = total > 0 ? static_cast<double>(done) / total : 0.0;
    jobs_->patch(jobId, {{"phase", "downloading"},
                         {"message", "Downloading public games and validating PGNs (" + std::to_string(done) + "/" +
                                         std::to_string(total) + " monthly archives, " + std::to_string(matched) + " matched)..."},
                         {"archivesProcessed", done},
                         {"archivesTotal", total},
                         {"matched", matched},
                         {"progress", std::round(frac * 900.0) / 10.0}});
  };
  chesscom::FetchOutcome out;
  try {
    out = chesscom::fetchGames(*chesscom_, *engine_, username, filters, maxArchives_, cb);
  } catch (const std::exception& e) {
    jobs_->finish(jobId, "failed", json{{"error", std::string("Fetch failed: ") + e.what()}}, "Fetch failed.");
    return;
  }
  for (const auto& e : out.errors) jobs_->addError(jobId, e);
  for (const auto& e : out.validationErrors) jobs_->addError(jobId, "Skipped malformed PGN: " + e);
  jobs_->patch(jobId, {{"skipped", out.skipped}, {"rawGames", out.rawGames}, {"skipReasons", out.skipReasons},
                       {"archivesProcessed", out.archivesProcessed}, {"archivesTotal", out.archivesTotal}});
  if (out.cancelled || job->cancelFlag->load()) {
    jobs_->finish(jobId, "cancelled", json{{"error", "Cancelled by user."}}, "Download cancelled.");
    return;
  }
  if (!out.ok) {
    json extra = {{"error", out.error},
                  {"username", username},
                  {"skipReasons", out.skipReasons},
                  {"skipped", out.skipped},
                  {"archivesTotal", out.archivesTotal},
                  {"archivesProcessed", out.archivesProcessed},
                  {"archivesFailed", out.archivesFailed},
                  {"rawGames", out.rawGames},
                  {"archives", json::array()},
                  {"validationErrors", out.validationErrors}};
    jobs_->finish(jobId, "failed", extra, out.error);
    return;
  }
  std::string fetchId = "ft_" + util::randomHex(8);
  json extra = {{"username", data::lowercase(username)},
                {"archivesTotal", out.archivesTotal},
                {"archivesProcessed", out.archivesProcessed},
                {"archivesFailed", out.archivesFailed},
                {"rawGames", out.rawGames},
                {"matched", out.matched},
                {"truncated", out.truncated},
                {"validationErrors", out.validationErrors}};
  if (out.truncated) extra["note"] = "The fetch stopped early because the game limit (maxGames) or archive limit was reached.";
  json summary = datasetSummaryJson(fetchId, out.dataset, false, extra);
  {
    std::lock_guard<std::mutex> lock(fetchedMu_);
    fetched_[fetchId] = FetchedEntry{std::move(out.dataset), summary, util::nowMs()};
  }
  jobs_->finish(jobId, "completed", summary,
                "Downloaded " + std::to_string(summary.value("gameCount", 0)) + " games (" +
                    std::to_string(out.skipped) + " skipped).");
}

// ---------------------------------------------------------------------------
// Jobs / fetched (temporary downloads)
// ---------------------------------------------------------------------------
void ApiServer::handleJobs(const httplib::Request&, httplib::Response& res) {
  json arr = json::array();
  for (auto& j : jobs_->list()) arr.push_back(jobs_->toJson(*j));
  setJson(res, json{{"jobs", arr}});
}

void ApiServer::handleJobGet(const httplib::Request& req, httplib::Response& res) {
  auto job = jobs_->get(req.matches[1]);
  if (!job) return setError(res, 404, "Job not found (it may have been pruned).");
  setJson(res, jobs_->toJson(*job));
}

void ApiServer::handleJobCancel(const httplib::Request& req, httplib::Response& res) {
  auto job = jobs_->get(req.matches[1]);
  if (!job) return setError(res, 404, "Job not found.");
  jobs_->cancel(job->id);
  setJson(res, jobs_->toJson(*job));
}

void ApiServer::handleFetchedGet(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  std::lock_guard<std::mutex> lock(fetchedMu_);
  auto it = fetched_.find(id);
  if (it == fetched_.end()) {
    return setError(res, 404, "Fetched dataset not found. Temporary downloads are lost when the server restarts; save the dataset to keep it, or fetch again.");
  }
  setJson(res, it->second.summary);
}

void ApiServer::handleFetchedDelete(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  std::lock_guard<std::mutex> lock(fetchedMu_);
  if (!fetched_.erase(id)) return setError(res, 404, "Fetched dataset not found.");
  setJson(res, json{{"deleted", true}, {"fetchId", id}});
}

// ---------------------------------------------------------------------------
// Saved datasets
// ---------------------------------------------------------------------------
void ApiServer::handleDatasetSave(const httplib::Request& req, httplib::Response& res) {
  json body;
  std::string err;
  if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
  std::string fetchId = body.value("fetchId", std::string(""));
  data::Dataset ds;
  {
    std::lock_guard<std::mutex> lock(fetchedMu_);
    auto it = fetched_.find(fetchId);
    if (it == fetched_.end()) {
      return setError(res, 404, "Fetched dataset not found. Load or download games first (temporary downloads are lost on restart).");
    }
    ds = it->second.dataset;
  }
  if (body.contains("name")) {
    if (!body["name"].is_string()) return setError(res, 400, "name must be a string");
    std::string name = trim(body["name"].get<std::string>());
    if (name.size() > 120) return setError(res, 400, "name must be at most 120 characters");
    if (!name.empty()) ds.name = name;
  }
  if (ds.name.empty()) ds.name = "Dataset";
  std::string id;
  if (!store_->saveDataset(ds, id, &err)) return setError(res, 400, err);
  setJson(res, json{{"id", id},
                    {"name", ds.name},
                    {"player", ds.player},
                    {"source", ds.source},
                    {"gameCount", ds.games.size()},
                    {"dateRange", {{"from", ds.dateFrom}, {"to", ds.dateTo}}},
                    {"saved", true},
                    {"path", store_->datasetPath(id)}});
}

void ApiServer::handleDatasetsList(const httplib::Request&, httplib::Response& res) {
  json arr = json::array();
  for (const auto& d : store_->listDatasets()) {
    arr.push_back(json{{"id", d.id}, {"name", d.name}, {"player", d.player}, {"source", d.source},
                       {"dateRange", {{"from", d.dateFrom}, {"to", d.dateTo}}}, {"games", d.games},
                       {"skipped", d.skipped}, {"sizeBytes", d.sizeBytes}, {"savedAt", d.savedAt},
                       {"canDelete", true}, {"file", store_->datasetPath(d.id)}});
  }
  setJson(res, json{{"datasets", arr}, {"dataDir", store_->dataDir()}});
}

void ApiServer::handleDatasetGet(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  data::Dataset ds;
  std::string err;
  if (!store_->loadDataset(id, ds, &err)) {
    if (err.find("cannot read") != std::string::npos || err.find("cannot open") != std::string::npos) {
      return setError(res, 404, "Dataset not found.");
    }
    return setError(res, 400, err);
  }
  setJson(res, datasetPreviewJson(id, ds));
}

void ApiServer::handleDatasetDelete(const httplib::Request& req, httplib::Response& res) {
  std::string err;
  if (!store_->deleteDataset(req.matches[1], &err)) return setError(res, 404, err);
  setJson(res, json{{"deleted", true}, {"id", std::string(req.matches[1])}});
}

void ApiServer::handleDatasetExport(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  data::Dataset ds;
  std::string err;
  if (!store_->loadDataset(id, ds, &err)) return setError(res, 404, "Dataset not found: " + err);
  if (ds.exportedAt.empty()) ds.exportedAt = util::nowIso8601();
  res.set_header("Content-Disposition", "attachment; filename=\"" + id + ".openknight-dataset.json\"");
  res.set_content(data::datasetToJson(ds).dump(1), "application/json; charset=utf-8");
}

void ApiServer::handleDatasetImportInspect(const httplib::Request& req, httplib::Response& res) {
  if (req.body.size() > data::kMaxDatasetBytes) {
    return setError(res, 413, "Dataset file exceeds the 32 MB import limit.");
  }
  json j;
  try {
    j = json::parse(req.body);
  } catch (...) {
    return setError(res, 400, "Uploaded file is not valid JSON.");
  }
  data::Dataset ds;
  std::string err;
  std::vector<std::string> warnings;
  if (!data::datasetFromJson(j, ds, &err, &warnings)) return setError(res, 400, "Invalid dataset: " + err);
  json preview = datasetPreviewJson("", ds);
  preview["format"] = "openknight-dataset";
  preview["formatVersion"] = 1;
  preview["totalBytes"] = req.body.size();
  std::string token = "tok_" + util::randomHex(12);
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    pruneTokensLocked();
    tokens_[token] = TokenEntry{"dataset", req.body, util::nowMs()};
  }
  setJson(res, json{{"token", token}, {"preview", preview}, {"warnings", warnings}, {"expiresInSec", kTokenTtlMs / 1000}});
}

void ApiServer::handleDatasetImport(const httplib::Request& req, httplib::Response& res) {
  std::string token = req.get_param_value("token");
  std::string bytes;
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    pruneTokensLocked();
    auto it = tokens_.find(token);
    if (it == tokens_.end() || it->second.kind != "dataset") {
      return setError(res, 404, "Import token not found or expired. Inspect the file again before importing.");
    }
    bytes = it->second.bytes;
  }
  json j;
  try {
    j = json::parse(bytes);
  } catch (...) {
    return setError(res, 400, "Uploaded file is not valid JSON.");
  }
  data::Dataset ds;
  std::string err;
  if (!data::datasetFromJson(j, ds, &err)) return setError(res, 400, "Invalid dataset: " + err);
  json body;
  if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
  if (body.contains("name")) {
    if (!body["name"].is_string()) return setError(res, 400, "name must be a string");
    std::string name = trim(body["name"].get<std::string>());
    if (name.size() > 120) return setError(res, 400, "name must be at most 120 characters");
    if (!name.empty()) ds.name = name;
  }
  std::string id;
  if (!store_->saveDataset(ds, id, &err)) return setError(res, 400, err);
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    tokens_.erase(token);
  }
  setJson(res, json{{"id", id}, {"name", ds.name}, {"player", ds.player}, {"source", ds.source},
                    {"gameCount", ds.games.size()}, {"saved", true}, {"bytesWritten", bytes.size()}});
}

// ---------------------------------------------------------------------------
// Models
// ---------------------------------------------------------------------------
void ApiServer::handleModelsList(const httplib::Request&, httplib::Response& res) {
  json arr = json::array();
  for (const auto& m : store_->listModels()) {
    arr.push_back(modelInfoJson(m.id, m.model, m.checksum, m.sizeBytes));
  }
  setJson(res, json{{"models", arr}, {"dataDir", store_->dataDir()}});
}

void ApiServer::handleModelGet(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  auto m = store_->getModel(id);
  if (!m) return setError(res, 404, "Model not found.");
  for (const auto& info : store_->listModels()) {
    if (info.id == id) return setJson(res, modelInfoJson(info.id, info.model, info.checksum, info.sizeBytes));
  }
  setJson(res, modelInfoJson(id, *m, "", 0));
}

void ApiServer::handleModelDelete(const httplib::Request& req, httplib::Response& res) {
  std::string err;
  if (!store_->deleteModel(req.matches[1], &err)) return setError(res, 404, err);
  setJson(res, json{{"deleted", true}, {"id", std::string(req.matches[1])}});
}

void ApiServer::handleModelExport(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  if (!app::Store::validId(id)) return setError(res, 400, "Invalid model id.");
  std::string bytes, err;
  if (!readWholeFile(store_->modelPath(id), style::kMaxModelBytes, bytes, &err)) return setError(res, 404, "Model not found: " + err);
  res.set_header("Content-Disposition", "attachment; filename=\"" + id + ".oknm\"");
  res.set_content(bytes, "application/octet-stream");
}

void ApiServer::handleModelInspect(const httplib::Request& req, httplib::Response& res) {
  if (req.body.size() > style::kMaxModelBytes) return setError(res, 413, "Model file exceeds the 8 MB import limit.");
  style::StyleModel model;
  std::string err;
  if (!style::deserializeModel(reinterpret_cast<const uint8_t*>(req.body.data()), req.body.size(), model, &err)) {
    return setError(res, 400, "Invalid model file: " + err);
  }
  std::string checksum = hex64(util::fnv1a64(reinterpret_cast<const uint8_t*>(req.body.data()), req.body.size()));
  json preview = modelInfoJson("", model, checksum, req.body.size());
  preview["format"] = "openknight-model";
  preview["formatVersion"] = 1;
  std::string token = "tok_" + util::randomHex(12);
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    pruneTokensLocked();
    tokens_[token] = TokenEntry{"model", req.body, util::nowMs()};
  }
  setJson(res, json{{"token", token}, {"preview", preview}, {"warnings", json::array()}, {"expiresInSec", kTokenTtlMs / 1000}});
}

void ApiServer::handleModelImport(const httplib::Request& req, httplib::Response& res) {
  std::string token = req.get_param_value("token");
  std::string bytes;
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    pruneTokensLocked();
    auto it = tokens_.find(token);
    if (it == tokens_.end() || it->second.kind != "model") {
      return setError(res, 404, "Import token not found or expired. Inspect the file again before importing.");
    }
    bytes = it->second.bytes;
  }
  style::StyleModel model;
  std::string err;
  if (!style::deserializeModel(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), model, &err)) {
    return setError(res, 400, "Invalid model file: " + err);
  }
  std::string id;
  if (!store_->addModel(model, id, &err)) return setError(res, 400, err);
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    tokens_.erase(token);
  }
  setJson(res, json{{"id", id}, {"imported", true}, {"model", findModelInfoJson(id)}});
}

// ---------------------------------------------------------------------------
// Checkpoints
// ---------------------------------------------------------------------------
namespace {
json checkpointInfoFromList(const app::CheckpointInfo& c) {
  return json{{"id", c.id}, {"formatVersion", 1}, {"name", c.name}, {"createdAt", c.createdAt},
              {"notes", c.notes}, {"player", c.player}, {"datasetName", c.datasetName},
              {"epochsDone", c.epochsDone}, {"targetEpochs", c.targetEpochs}, {"examples", c.examples},
              {"games", c.games}, {"hidden", c.hidden}, {"valAccuracy", round4(c.valAccuracy)},
              {"trainLoss", round4(c.trainLoss)}, {"sizeBytes", c.sizeBytes}};
}
}  // namespace

void ApiServer::handleCheckpointsList(const httplib::Request&, httplib::Response& res) {
  json arr = json::array();
  for (const auto& c : store_->listCheckpoints()) arr.push_back(checkpointInfoFromList(c));
  setJson(res, json{{"checkpoints", arr}, {"note", "Checkpoints are self-contained (model + optimizer state + training positions) and can be resumed to train more epochs."}});
}

void ApiServer::handleCheckpointGet(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  style::Checkpoint ck;
  std::string err;
  if (!store_->loadCheckpoint(id, ck, &err)) return setError(res, 404, "Checkpoint not found or invalid: " + err);
  setJson(res, json{{"id", id}, {"formatVersion", 1}, {"name", ck.name}, {"createdAt", ck.createdAt}, {"notes", ck.notes},
                    {"player", ck.player}, {"datasetName", ck.datasetName}, {"datasetSource", ck.datasetSource},
                    {"datasetGames", ck.datasetGames}, {"epochsDone", ck.state.epochsDone},
                    {"targetEpochs", ck.config.epochs}, {"examples", ck.examples.size()},
                    {"hidden", ck.model.hidden}, {"config", trainCfgJson(ck.config)},
                    {"state", {{"epochsDone", ck.state.epochsDone}, {"globalStep", ck.state.globalStep},
                               {"trainLoss", ck.state.trainLoss}, {"valLoss", ck.state.valLoss},
                               {"trainAccuracy", ck.state.trainAccuracy}, {"valAccuracy", ck.state.valAccuracy},
                               {"examplesTrained", ck.state.examplesTrained}}},
                    {"note", "Resume from this checkpoint via POST /api/training/start with resumeCheckpointId."}});
}

void ApiServer::handleCheckpointDelete(const httplib::Request& req, httplib::Response& res) {
  std::string err;
  if (!store_->deleteCheckpoint(req.matches[1], &err)) return setError(res, 404, err);
  setJson(res, json{{"deleted", true}, {"id", std::string(req.matches[1])}});
}

void ApiServer::handleCheckpointExport(const httplib::Request& req, httplib::Response& res) {
  std::string id = req.matches[1];
  if (!app::Store::validId(id)) return setError(res, 400, "Invalid checkpoint id.");
  std::string bytes, err;
  if (!readWholeFile(store_->checkpointPath(id), style::kMaxCheckpointBytes, bytes, &err)) {
    return setError(res, 404, "Checkpoint not found: " + err);
  }
  res.set_header("Content-Disposition", "attachment; filename=\"" + id + ".okck\"");
  res.set_content(bytes, "application/octet-stream");
}

void ApiServer::handleCheckpointInspect(const httplib::Request& req, httplib::Response& res) {
  if (req.body.size() > style::kMaxCheckpointBytes) return setError(res, 413, "Checkpoint file exceeds the 64 MB import limit.");
  const uint8_t* data = reinterpret_cast<const uint8_t*>(req.body.data());
  {
    std::string headerStr, err;
    if (!style::readCheckpointHeaderJson(data, req.body.size(), headerStr, &err)) {
      return setError(res, 400, "Invalid checkpoint file: " + err);
    }
  }
  style::Checkpoint ck;
  std::string err;
  if (!style::deserializeCheckpoint(data, req.body.size(), ck, &err)) {
    return setError(res, 400, "Invalid checkpoint file: " + err);
  }
  json preview{{"format", "openknight-checkpoint"},
               {"formatVersion", 1},
               {"name", ck.name},
               {"createdAt", ck.createdAt},
               {"notes", ck.notes},
               {"player", ck.player},
               {"datasetName", ck.datasetName},
               {"datasetSource", ck.datasetSource},
               {"datasetGames", ck.datasetGames},
               {"epochsDone", ck.state.epochsDone},
               {"targetEpochs", ck.config.epochs},
               {"hidden", ck.model.hidden},
               {"examples", ck.examples.size()},
               {"valAccuracy", round4(ck.state.valAccuracy)},
               {"trainLoss", round4(ck.state.trainLoss)},
               {"sizeBytes", req.body.size()},
               {"checksum", hex64(util::fnv1a64(data, req.body.size()))},
               {"checksumValid", true}};
  std::string token = "tok_" + util::randomHex(12);
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    pruneTokensLocked();
    tokens_[token] = TokenEntry{"checkpoint", req.body, util::nowMs()};
  }
  setJson(res, json{{"token", token}, {"preview", preview}, {"warnings", json::array()}, {"expiresInSec", kTokenTtlMs / 1000}});
}

void ApiServer::handleCheckpointImport(const httplib::Request& req, httplib::Response& res) {
  std::string token = req.get_param_value("token");
  std::string bytes;
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    pruneTokensLocked();
    auto it = tokens_.find(token);
    if (it == tokens_.end() || it->second.kind != "checkpoint") {
      return setError(res, 404, "Import token not found or expired. Inspect the file again before importing.");
    }
    bytes = it->second.bytes;
  }
  style::Checkpoint ck;
  std::string err;
  if (!style::deserializeCheckpoint(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), ck, &err)) {
    return setError(res, 400, "Invalid checkpoint file: " + err);
  }
  std::string id;
  if (!store_->saveCheckpoint(std::move(ck), id, &err)) return setError(res, 400, err);
  {
    std::lock_guard<std::mutex> lock(tokenMu_);
    tokens_.erase(token);
  }
  json info = nullptr;
  for (const auto& c : store_->listCheckpoints()) {
    if (c.id == id) info = checkpointInfoFromList(c);
  }
  setJson(res, json{{"id", id}, {"imported", true}, {"checkpoint", info}});
}

// ---------------------------------------------------------------------------
// Training history
// ---------------------------------------------------------------------------
void ApiServer::handleTrainingHistory(const httplib::Request&, httplib::Response& res) {
  json arr = json::array();
  for (const auto& e : store_->trainingHistory()) {
    arr.push_back(json{{"id", e.id}, {"startedAt", e.startedAt}, {"finishedAt", e.finishedAt}, {"state", e.state},
                       {"modelId", e.modelId}, {"modelName", e.modelName}, {"player", e.player},
                       {"source", e.source}, {"datasetName", e.datasetName},
                       {"resumeCheckpointId", e.resumeCheckpointId}, {"games", e.games},
                       {"examples", e.examples}, {"epochsDone", e.epochsDone},
                       {"valAccuracy", round4(e.valAccuracy)}, {"valLoss", round4(e.valLoss)},
                       {"trainLoss", round4(e.trainLoss)}, {"error", e.error}});
  }
  setJson(res, json{{"entries", arr}});
}

// ---------------------------------------------------------------------------
// Games
// ---------------------------------------------------------------------------
namespace {
std::string gameIdOf(const httplib::Request& req) { return req.matches[1]; }
}  // namespace

void ApiServer::handleGameNew(const httplib::Request& req, httplib::Response& res) {
  try {
    json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
    app::NewGameRequest r;
    if (!body.contains("modelId") || !body["modelId"].is_string()) return setError(res, 400, "modelId is required");
    r.modelId = body["modelId"].get<std::string>();
    if (body.contains("playerColor")) {
      if (!body["playerColor"].is_string()) return setError(res, 400, "playerColor must be white, black or random");
      r.playerColor = body["playerColor"].get<std::string>();
    }
    r.bot = app::GameManager::validateBotSettings(body.contains("settings") ? body["settings"] : json::object());
    r.tc = app::GameManager::validateTimeControl(body.contains("timeControl") ? body["timeControl"] : json::object());
    setJson(res, games_->newGame(r));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, std::string("Could not start game: ") + e.what());
  }
}

void ApiServer::handleGameGet(const httplib::Request& req, httplib::Response& res) {
  try {
    setJson(res, games_->getState(gameIdOf(req)));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

void ApiServer::handleGameMove(const httplib::Request& req, httplib::Response& res) {
  try {
    json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
    if (!body.contains("from") || !body["from"].is_string() || !body.contains("to") || !body["to"].is_string()) {
      return setError(res, 400, "from and to squares are required");
    }
    std::string from = body["from"].get<std::string>(), to = body["to"].get<std::string>(), promo;
    if (body.contains("promotion") && body["promotion"].is_string()) promo = body["promotion"].get<std::string>();
    setJson(res, games_->makeMove(gameIdOf(req), from, to, promo));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, std::string("Move failed: ") + e.what());
  }
}

void ApiServer::handleGameUndo(const httplib::Request& req, httplib::Response& res) {
  try {
    setJson(res, games_->undo(gameIdOf(req)));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

void ApiServer::handleGameResign(const httplib::Request& req, httplib::Response& res) {
  try {
    json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
    bool confirm = body.contains("confirm") && body["confirm"].is_boolean() && body["confirm"].get<bool>();
    setJson(res, games_->resign(gameIdOf(req), confirm));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

void ApiServer::handleGameDraw(const httplib::Request& req, httplib::Response& res) {
  try {
    json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
    std::string action = body.value("action", std::string("offer"));
    if (action == "offer") {
      setJson(res, games_->offerDraw(gameIdOf(req)));
    } else if (action == "accept") {
      setJson(res, games_->respondDraw(gameIdOf(req), true));
    } else if (action == "decline") {
      setJson(res, games_->respondDraw(gameIdOf(req), false));
    } else {
      setError(res, 400, "action must be offer, accept or decline");
    }
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

void ApiServer::handleGameRematch(const httplib::Request& req, httplib::Response& res) {
  try {
    json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) return setError(res, 400, err);
    bool swap = body.contains("swapColors") && body["swapColors"].is_boolean() && body["swapColors"].get<bool>();
    setJson(res, games_->rematch(gameIdOf(req), swap));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

void ApiServer::handleGameHint(const httplib::Request& req, httplib::Response& res) {
  try {
    setJson(res, games_->hint(gameIdOf(req)));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

void ApiServer::handleGameTimeout(const httplib::Request& req, httplib::Response& res) {
  try {
    setJson(res, games_->checkTimeout(gameIdOf(req)));
  } catch (const app::GameError& e) {
    setError(res, e.status, e.what());
  } catch (const std::exception& e) {
    setError(res, 500, e.what());
  }
}

// ---------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------
void ApiServer::handleStats(const httplib::Request& req, httplib::Response& res) {
  bool includePractice = false;
  std::string ip = req.get_param_value("includePractice");
  if (ip == "1" || ip == "true") includePractice = true;
  std::string modelFilter = req.get_param_value("modelId");
  json records = store_->statsRecords();

  json overall = {{"n", 0}, {"wins", 0}, {"draws", 0}, {"losses", 0}};
  std::map<std::string, json> byModel;
  std::map<std::string, json> bySettings;
  json recent = json::array();
  int excludedPractice = 0, totalStored = static_cast<int>(records.size());

  for (auto it = records.rbegin(); it != records.rend(); ++it) {
    const json& r = *it;
    bool practice = r.value("practice", false);
    if (practice && !includePractice) {
      ++excludedPractice;
      continue;
    }
    std::string modelId = r.value("modelId", std::string(""));
    if (!modelFilter.empty() && modelId != modelFilter) continue;
    std::string botResult = r.value("botResult", std::string("draw"));
    if (botResult != "win" && botResult != "loss" && botResult != "draw") botResult = "draw";
    bumpResult(overall, botResult);

    json settings = r.contains("settings") && r["settings"].is_object() ? r["settings"] : json::object();
    int strength = settings.value("strength", 0);
    double randomness = settings.value("randomness", 0.0);
    int analysisDepth = settings.value("analysisDepth", 0);
    json tc = r.contains("timeControl") && r["timeControl"].is_object() ? r["timeControl"] : json::object();
    int initialSec = tc.value("initialSec", 0);
    int incrementSec = tc.value("incrementSec", 0);
    std::string modelName = r.value("modelName", std::string(""));
    std::string player = r.value("modelPlayer", std::string(""));

    {
      auto& g = byModel[modelId];
      if (g.is_null() || !g.is_object()) {
        g = json{{"modelId", modelId}, {"modelName", modelName}, {"modelPlayer", player},
                 {"n", 0}, {"wins", 0}, {"draws", 0}, {"losses", 0}};
      } else if (g["modelName"] == "" && !modelName.empty()) {
        g["modelName"] = modelName;
      }
      bumpResult(g, botResult);
    }
    {
      std::ostringstream key;
      key << modelId << "|s" << strength << "|r" << std::llround(randomness * 100.0) << "|d" << analysisDepth << "|t"
          << initialSec << "+" << incrementSec;
      auto& g = bySettings[key.str()];
      if (!g.is_object()) {
        g = json{{"modelId", modelId},
                 {"modelName", modelName},
                 {"modelPlayer", player},
                 {"settings", {{"strength", strength},
                               {"randomness", randomness},
                               {"analysisDepth", analysisDepth},
                               {"timeControl", {{"initialSec", initialSec}, {"incrementSec", incrementSec}}}}},
                 {"n", 0}, {"wins", 0}, {"draws", 0}, {"losses", 0}};
      }
      bumpResult(g, botResult);
    }
    if (recent.size() < 50) {
      recent.push_back(json{{"gameId", r.value("gameId", std::string(""))},
                            {"startedAt", r.value("startedAt", std::string(""))},
                            {"finishedAt", r.value("finishedAt", std::string(""))},
                            {"modelId", modelId},
                            {"modelName", modelName},
                            {"modelPlayer", player},
                            {"playerColor", r.value("playerColor", std::string(""))},
                            {"botResult", botResult},
                            {"reason", r.value("reason", std::string(""))},
                            {"practice", practice},
                            {"plies", r.value("plies", 0)},
                            {"settings", settings},
                            {"timeControl", tc}});
    }
  }

  auto collect = [](std::map<std::string, json>& m) {
    std::vector<json> v;
    for (auto& [k, g] : m) {
      finalizeGroup(g);
      v.push_back(g);
    }
    std::stable_sort(v.begin(), v.end(), [](const json& a, const json& b) {
      if (a.value("n", 0) != b.value("n", 0)) return a.value("n", 0) > b.value("n", 0);
      return a.value("modelId", std::string("")) + a.value("modelName", std::string("")) <
             b.value("modelId", std::string("")) + b.value("modelName", std::string(""));
    });
    return json(v);
  };
  finalizeGroup(overall);
  overall["practiceExcluded"] = excludedPractice;
  overall["totalStored"] = totalStored;
  json j{{"overall", overall},
         {"byModel", collect(byModel)},
         {"byModelAndSettings", collect(bySettings)},
         {"recentGames", recent},
         {"includesPractice", includePractice},
         {"smallSampleThreshold", kSmallSampleThreshold},
         {"dataFile", (fs::path(store_->dataDir()) / "stats.json").string()},
         {"note", "Rates are from your own games against style models. wins = bot wins (player losses), losses = bot losses (player wins), draws = draws. "
                  "Groups with n < " + std::to_string(kSmallSampleThreshold) + " are flagged as small samples. "
                  "Practice games (those using undo) are excluded unless includePractice is set."}};
  setJson(res, j);
}

void ApiServer::handleStatsGame(const httplib::Request& req, httplib::Response& res) {
  json record;
  if (!store_->findGameRecord(req.matches[1], record)) {
    return setError(res, 404, "Game record not found in statistics (it may have been trimmed or never finished).");
  }
  setJson(res, record);
}

}  // namespace server
