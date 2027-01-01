// HTTP API + static frontend for OpenKnight (cpp-httplib).
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/game.hpp"
#include "app/store.hpp"
#include "data/chesscom.hpp"
#include "data/dataset.hpp"
#include "engine/engine_service.hpp"
#include "httplib/httplib.h"
#include "server/jobs.hpp"

namespace server {

class ApiServer {
 public:
  struct Options {
    std::string rootDir;
    std::string dataDir;
    std::string enginePath;
    std::string host = "127.0.0.1";
    int port = 8080;
    std::string chesscomBaseUrl = "https://api.chess.com/pub";
    int chesscomMinIntervalMs = 500;
    int chesscomRetryBaseMs = 2000;
    int maxArchives = 60;
  };

  explicit ApiServer(Options opts);
  ~ApiServer();

  // Initialises storage, engine and sample data. Storage failures are fatal
  // (returns false); a missing Stockfish engine is not (returns true with
  // engine.available == false so the UI can show repair instructions).
  bool init(std::string* error);
  void registerRoutes(httplib::Server& svr);
  int run(std::string* error);

 private:
  // --- helpers ---
  void launch(std::function<void()> fn);
  std::string samplePath(const std::string& fileName) const;
  bool loadSampleDataset(data::Dataset& out, std::string* error) const;
  void pruneTokensLocked();
  nlohmann::json engineJson() const;
  nlohmann::json modelInfoJson(const std::string& id, const style::StyleModel& m, const std::string& checksum,
                               size_t sizeBytes) const;
  nlohmann::json findModelInfoJson(const std::string& id);
  nlohmann::json datasetSummaryJson(const std::string& fetchId, const data::Dataset& ds, bool isSample,
                                    const nlohmann::json& extra) const;
  nlohmann::json datasetPreviewJson(const std::string& id, const data::Dataset& ds) const;

  // --- handlers ---
  void handleInfo(const httplib::Request&, httplib::Response&);
  void handleEngineConfigure(const httplib::Request&, httplib::Response&);
  void handleLookup(const httplib::Request&, httplib::Response&);
  void handleFetch(const httplib::Request&, httplib::Response&);
  void handleSampleLoad(const httplib::Request&, httplib::Response&);
  void handleJobs(const httplib::Request&, httplib::Response&);
  void handleJobGet(const httplib::Request&, httplib::Response&);
  void handleJobCancel(const httplib::Request&, httplib::Response&);
  void handleFetchedGet(const httplib::Request&, httplib::Response&);
  void handleFetchedDelete(const httplib::Request&, httplib::Response&);
  void handleDatasetSave(const httplib::Request&, httplib::Response&);
  void handleDatasetsList(const httplib::Request&, httplib::Response&);
  void handleDatasetGet(const httplib::Request&, httplib::Response&);
  void handleDatasetDelete(const httplib::Request&, httplib::Response&);
  void handleDatasetExport(const httplib::Request&, httplib::Response&);
  void handleDatasetImportInspect(const httplib::Request&, httplib::Response&);
  void handleDatasetImport(const httplib::Request&, httplib::Response&);
  void handleTrainingStart(const httplib::Request&, httplib::Response&);
  void handleTrainingHistory(const httplib::Request&, httplib::Response&);
  void handleModelsList(const httplib::Request&, httplib::Response&);
  void handleModelGet(const httplib::Request&, httplib::Response&);
  void handleModelDelete(const httplib::Request&, httplib::Response&);
  void handleModelExport(const httplib::Request&, httplib::Response&);
  void handleModelInspect(const httplib::Request&, httplib::Response&);
  void handleModelImport(const httplib::Request&, httplib::Response&);
  void handleCheckpointsList(const httplib::Request&, httplib::Response&);
  void handleCheckpointGet(const httplib::Request&, httplib::Response&);
  void handleCheckpointDelete(const httplib::Request&, httplib::Response&);
  void handleCheckpointExport(const httplib::Request&, httplib::Response&);
  void handleCheckpointInspect(const httplib::Request&, httplib::Response&);
  void handleCheckpointImport(const httplib::Request&, httplib::Response&);
  void handleGameNew(const httplib::Request&, httplib::Response&);
  void handleGameGet(const httplib::Request&, httplib::Response&);
  void handleGameMove(const httplib::Request&, httplib::Response&);
  void handleGameUndo(const httplib::Request&, httplib::Response&);
  void handleGameResign(const httplib::Request&, httplib::Response&);
  void handleGameDraw(const httplib::Request&, httplib::Response&);
  void handleGameRematch(const httplib::Request&, httplib::Response&);
  void handleGameHint(const httplib::Request&, httplib::Response&);
  void handleGameTimeout(const httplib::Request&, httplib::Response&);
  void handleStats(const httplib::Request&, httplib::Response&);
  void handleStatsGame(const httplib::Request&, httplib::Response&);

  // --- background work ---
  void runFetchJob(std::shared_ptr<Job> job, std::string username, data::Filters filters);
  void runSampleJob(std::shared_ptr<Job> job);
  void runTrainingJob(std::shared_ptr<Job> job, std::shared_ptr<struct TrainingContext> ctx);

  struct FetchedEntry {
    data::Dataset dataset;
    nlohmann::json summary;
    int64_t createdAtMs = 0;
  };
  struct TokenEntry {
    std::string kind;  // dataset | model | checkpoint
    std::string bytes;
    int64_t createdAtMs = 0;
  };

  Options opts_;
  std::string rootDir_;
  std::string dataDir_;
  std::string frontendDir_;
  std::string samplesDir_;
  int maxArchives_ = 60;

  std::unique_ptr<app::Store> store_;
  std::unique_ptr<engine::EngineService> engine_;
  std::unique_ptr<app::GameManager> games_;
  std::unique_ptr<JobManager> jobs_;
  std::unique_ptr<chesscom::Client> chesscom_;

  std::mutex fetchedMu_;
  std::map<std::string, FetchedEntry> fetched_;
  std::mutex tokenMu_;
  std::map<std::string, TokenEntry> tokens_;

  std::mutex trainingMu_;
  bool trainingActive_ = false;

  std::mutex threadsMu_;
  std::vector<std::thread> threads_;
};

}  // namespace server
