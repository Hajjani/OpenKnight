// Local file store: datasets, models, checkpoints, training history and
// completed-game statistics. Everything is written below one data directory
// (default ./data) and nothing leaves the machine.
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "data/dataset.hpp"
#include "style/model.hpp"

namespace app {

struct ModelInfo {
  std::string id;
  style::StyleModel model;
  std::string checksum;
  size_t sizeBytes = 0;
};

struct CheckpointInfo {
  std::string id;
  std::string name;
  std::string createdAt;
  std::string notes;
  std::string player;
  std::string datasetName;
  int epochsDone = 0;
  int targetEpochs = 0;
  int stateEpochs = 0;
  int examples = 0;
  int games = 0;
  int hidden = 0;
  double valAccuracy = 0;
  double trainLoss = 0;
  size_t sizeBytes = 0;
};

struct TrainingHistoryEntry {
  std::string id;
  std::string startedAt;
  std::string finishedAt;
  std::string state;  // completed | failed | cancelled
  std::string modelId;
  std::string modelName;
  std::string player;
  std::string source;
  std::string datasetName;
  std::string resumeCheckpointId;
  int games = 0;
  int examples = 0;
  int epochsDone = 0;
  double valAccuracy = 0;
  double valLoss = 0;
  double trainLoss = 0;
  std::string error;
};

struct StoredDatasetInfo {
  std::string id;
  std::string name;
  std::string player;
  std::string source;
  std::string dateFrom;
  std::string dateTo;
  int games = 0;
  int skipped = 0;
  size_t sizeBytes = 0;
  std::string savedAt;
};

class Store {
 public:
  Store(std::string dataDir, std::string rootDir);
  bool init(std::string* error);

  const std::string& dataDir() const { return dataDir_; }
  const std::string& rootDir() const { return rootDir_; }
  static bool validId(const std::string& id);

  // ---- datasets ----
  bool saveDataset(data::Dataset ds, std::string& id, std::string* error);
  bool loadDataset(const std::string& id, data::Dataset& out, std::string* error);
  std::vector<StoredDatasetInfo> listDatasets();
  bool deleteDataset(const std::string& id, std::string* error);
  std::string datasetPath(const std::string& id) const;

  // ---- models ----
  bool loadModelsFromDisk(std::vector<std::string>* warnings = nullptr);
  bool addModel(style::StyleModel model, std::string& id, std::string* error);
  std::vector<ModelInfo> listModels();
  std::shared_ptr<const style::StyleModel> getModel(const std::string& id);
  bool deleteModel(const std::string& id, std::string* error);
  std::string modelPath(const std::string& id) const;

  // ---- checkpoints ----
  bool saveCheckpoint(style::Checkpoint ckpt, std::string& id, std::string* error);
  bool loadCheckpoint(const std::string& id, style::Checkpoint& out, std::string* error);
  std::vector<CheckpointInfo> listCheckpoints();
  bool deleteCheckpoint(const std::string& id, std::string* error);
  std::string checkpointPath(const std::string& id) const;

  // ---- training history ----
  void addTrainingHistory(TrainingHistoryEntry entry);
  std::vector<TrainingHistoryEntry> trainingHistory();

  // ---- statistics (completed games) ----
  bool addCompletedGame(const nlohmann::json& record, std::string* error);
  nlohmann::json statsRecords();
  bool findGameRecord(const std::string& gameId, nlohmann::json& out);

 private:
  bool writeFileAtomic(const std::string& path, const void* data, size_t len, std::string* error);
  bool writeTextAtomic(const std::string& path, const std::string& text, std::string* error);
  void saveHistoryLocked();
  void saveStatsLocked();

  std::string dataDir_;
  std::string rootDir_;
  mutable std::recursive_mutex mu_;
  std::map<std::string, std::shared_ptr<const style::StyleModel>> models_;
  std::map<std::string, std::string> modelChecksums_;
  std::map<std::string, size_t> modelSizes_;
  nlohmann::json stats_ = nlohmann::json::object({{"games", nlohmann::json::array()}});
  nlohmann::json history_ = nlohmann::json::object({{"entries", nlohmann::json::array()}});
};

}  // namespace app
