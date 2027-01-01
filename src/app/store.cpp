#include "app/store.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "util/util.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace app {

namespace {
bool readFileBytes(const std::string& path, std::vector<uint8_t>& out, size_t maxBytes, std::string* error) {
  std::error_code ec;
  auto sz = fs::file_size(path, ec);
  if (ec) {
    if (error) *error = "cannot read file: " + path;
    return false;
  }
  if (sz > maxBytes) {
    if (error) *error = "file exceeds size limit (" + std::to_string(sz) + " bytes)";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open file: " + path;
    return false;
  }
  out.resize(static_cast<size_t>(sz));
  if (sz > 0) in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
  if (!in && sz > 0) {
    if (error) *error = "failed to read file: " + path;
    return false;
  }
  return true;
}

bool readFileText(const std::string& path, size_t maxBytes, std::string& out, std::string* error) {
  std::vector<uint8_t> bytes;
  if (!readFileBytes(path, bytes, maxBytes, error)) return false;
  out.assign(bytes.begin(), bytes.end());
  return true;
}

std::string hex64(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return buf;
}
}  // namespace

Store::Store(std::string dataDir, std::string rootDir) : dataDir_(std::move(dataDir)), rootDir_(std::move(rootDir)) {}

bool Store::validId(const std::string& id) {
  if (id.empty() || id.size() > 64) return false;
  for (unsigned char c : id) {
    if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
  }
  return true;
}

std::string Store::datasetPath(const std::string& id) const { return (fs::path(dataDir_) / "datasets" / (id + ".json")).string(); }
std::string Store::modelPath(const std::string& id) const { return (fs::path(dataDir_) / "models" / (id + ".oknm")).string(); }
std::string Store::checkpointPath(const std::string& id) const { return (fs::path(dataDir_) / "checkpoints" / (id + ".okck")).string(); }

bool Store::writeFileAtomic(const std::string& path, const void* data, size_t len, std::string* error) {
  std::string tmp = path + ".tmp-" + util::randomHex(4);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot create file " + tmp;
      return false;
    }
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
    out.flush();
    if (!out) {
      if (error) *error = "failed writing file " + tmp;
      std::remove(tmp.c_str());
      return false;
    }
  }
  if (std::rename(tmp.c_str(), path.c_str()) != 0) {
    if (error) *error = "failed to move temporary file into place: " + path;
    std::remove(tmp.c_str());
    return false;
  }
  return true;
}

bool Store::writeTextAtomic(const std::string& path, const std::string& text, std::string* error) {
  return writeFileAtomic(path, text.data(), text.size(), error);
}

bool Store::init(std::string* error) {
  try {
    fs::create_directories(fs::path(dataDir_) / "datasets");
    fs::create_directories(fs::path(dataDir_) / "models");
    fs::create_directories(fs::path(dataDir_) / "checkpoints");
  } catch (const std::exception& e) {
    if (error) *error = std::string("cannot create data directories: ") + e.what();
    return false;
  }
  {
    std::string text, err;
    if (fs::exists(fs::path(dataDir_) / "stats.json")) {
      if (readFileText((fs::path(dataDir_) / "stats.json").string(), 32u << 20, text, &err)) {
        try {
          json j = json::parse(text);
          if (j.is_object() && j.contains("games") && j["games"].is_array()) stats_ = j;
        } catch (...) {
          std::cerr << "[store] warning: stats.json is malformed; starting with empty stats\n";
        }
      }
    }
    if (fs::exists(fs::path(dataDir_) / "training_history.json")) {
      if (readFileText((fs::path(dataDir_) / "training_history.json").string(), 4u << 20, text, &err)) {
        try {
          json j = json::parse(text);
          if (j.is_object() && j.contains("entries") && j["entries"].is_array()) history_ = j;
        } catch (...) {
          std::cerr << "[store] warning: training_history.json is malformed; starting with empty history\n";
        }
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Datasets
// ---------------------------------------------------------------------------
bool Store::saveDataset(data::Dataset ds, std::string& id, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (ds.games.empty()) {
    if (error) *error = "cannot save an empty dataset";
    return false;
  }
  if (static_cast<int>(ds.games.size()) > data::kMaxDatasetGames) {
    if (error) *error = "dataset has too many games";
    return false;
  }
  if (ds.exportedAt.empty()) ds.exportedAt = util::nowIso8601();
  if (ds.name.empty()) ds.name = "Dataset";
  json j = data::datasetToJson(ds);
  std::string text = j.dump(1);
  if (text.size() > data::kMaxDatasetBytes) {
    if (error) *error = "dataset exceeds the 32 MB limit";
    return false;
  }
  for (int attempt = 0; attempt < 10; ++attempt) {
    std::string candidate = "ds_" + util::randomHex(6);
    if (fs::exists(datasetPath(candidate))) continue;
    if (!writeTextAtomic(datasetPath(candidate), text, error)) return false;
    id = candidate;
    return true;
  }
  if (error) *error = "could not allocate a dataset id";
  return false;
}

bool Store::loadDataset(const std::string& id, data::Dataset& out, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!validId(id)) {
    if (error) *error = "invalid dataset id";
    return false;
  }
  std::string text;
  if (!readFileText(datasetPath(id), data::kMaxDatasetBytes, text, error)) return false;
  json j;
  try {
    j = json::parse(text);
  } catch (const std::exception& e) {
    if (error) *error = std::string("dataset file is not valid JSON: ") + e.what();
    return false;
  }
  std::string err;
  if (!data::datasetFromJson(j, out, &err)) {
    if (error) *error = "dataset validation failed: " + err;
    return false;
  }
  return true;
}

std::vector<StoredDatasetInfo> Store::listDatasets() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  std::vector<StoredDatasetInfo> out;
  std::error_code ec;
  fs::path dir = fs::path(dataDir_) / "datasets";
  if (!fs::exists(dir, ec)) return out;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
    std::string id = entry.path().stem().string();
    if (!validId(id)) continue;
    std::string text, err;
    if (!readFileText(entry.path().string(), data::kMaxDatasetBytes, text, &err)) continue;
    try {
      json j = json::parse(text);
      data::Dataset ds;
      if (!data::datasetFromJson(j, ds, &err)) continue;
      StoredDatasetInfo info;
      info.id = id;
      info.name = ds.name;
      info.player = ds.player;
      info.source = ds.source;
      info.dateFrom = ds.dateFrom;
      info.dateTo = ds.dateTo;
      info.games = static_cast<int>(ds.games.size());
      info.skipped = ds.skipped;
      info.sizeBytes = text.size();
      info.savedAt = ds.exportedAt;
      out.push_back(info);
    } catch (...) {
      std::cerr << "[store] warning: skipping malformed dataset file " << entry.path() << "\n";
    }
  }
  std::sort(out.begin(), out.end(), [](const StoredDatasetInfo& a, const StoredDatasetInfo& b) { return a.savedAt > b.savedAt; });
  return out;
}

bool Store::deleteDataset(const std::string& id, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!validId(id)) {
    if (error) *error = "invalid dataset id";
    return false;
  }
  std::error_code ec;
  if (!fs::exists(datasetPath(id), ec)) {
    if (error) *error = "dataset not found";
    return false;
  }
  if (!fs::remove(datasetPath(id), ec)) {
    if (error) *error = "failed to delete dataset file";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Models
// ---------------------------------------------------------------------------
bool Store::loadModelsFromDisk(std::vector<std::string>* warnings) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  models_.clear();
  modelChecksums_.clear();
  modelSizes_.clear();
  std::error_code ec;
  fs::path dir = fs::path(dataDir_) / "models";
  if (!fs::exists(dir, ec)) return true;
  std::vector<std::string> warns;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".oknm") continue;
    std::string id = entry.path().stem().string();
    if (!validId(id)) continue;
    std::vector<uint8_t> bytes;
    std::string err;
    if (!readFileBytes(entry.path().string(), bytes, style::kMaxModelBytes, &err)) {
      warns.push_back("model " + id + ": " + err);
      continue;
    }
    auto model = std::make_shared<style::StyleModel>();
    if (!style::deserializeModel(bytes.data(), bytes.size(), *model, &err)) {
      warns.push_back("model " + id + ": " + err);
      continue;
    }
    models_[id] = model;
    modelSizes_[id] = bytes.size();
    modelChecksums_[id] = hex64(util::fnv1a64(bytes.data(), bytes.size()));
  }
  for (const auto& w : warns) std::cerr << "[store] warning: " << w << "\n";
  if (warnings) *warnings = warns;
  return true;
}

bool Store::addModel(style::StyleModel model, std::string& id, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!model.wellFormed()) {
    if (error) *error = "model is not well formed";
    return false;
  }
  std::vector<uint8_t> bytes = style::serializeModel(model, error);
  if (bytes.empty()) return false;
  for (int attempt = 0; attempt < 10; ++attempt) {
    std::string candidate = "mdl_" + util::randomHex(6);
    if (models_.count(candidate) || fs::exists(modelPath(candidate))) continue;
    if (!writeFileAtomic(modelPath(candidate), bytes.data(), bytes.size(), error)) return false;
    models_[candidate] = std::make_shared<style::StyleModel>(std::move(model));
    modelSizes_[candidate] = bytes.size();
    modelChecksums_[candidate] = hex64(util::fnv1a64(bytes.data(), bytes.size()));
    id = candidate;
    return true;
  }
  if (error) *error = "could not allocate a model id";
  return false;
}

std::vector<ModelInfo> Store::listModels() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  std::vector<ModelInfo> out;
  for (const auto& [id, m] : models_) {
    ModelInfo info;
    info.id = id;
    info.model = *m;
    info.checksum = modelChecksums_[id];
    info.sizeBytes = modelSizes_[id];
    out.push_back(std::move(info));
  }
  std::sort(out.begin(), out.end(), [](const ModelInfo& a, const ModelInfo& b) {
    if (a.model.meta.createdAt != b.model.meta.createdAt) return a.model.meta.createdAt > b.model.meta.createdAt;
    return a.id < b.id;
  });
  return out;
}

std::shared_ptr<const style::StyleModel> Store::getModel(const std::string& id) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  auto it = models_.find(id);
  if (it == models_.end()) return nullptr;
  return it->second;
}

bool Store::deleteModel(const std::string& id, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!validId(id)) {
    if (error) *error = "invalid model id";
    return false;
  }
  std::error_code ec;
  if (!fs::exists(modelPath(id), ec)) {
    if (error) *error = "model not found";
    return false;
  }
  if (!fs::remove(modelPath(id), ec)) {
    if (error) *error = "failed to delete model file";
    return false;
  }
  models_.erase(id);
  modelChecksums_.erase(id);
  modelSizes_.erase(id);
  return true;
}

// ---------------------------------------------------------------------------
// Checkpoints
// ---------------------------------------------------------------------------
bool Store::saveCheckpoint(style::Checkpoint ckpt, std::string& id, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (ckpt.createdAt.empty()) ckpt.createdAt = util::nowIso8601();
  std::string newId;
  for (int attempt = 0; attempt < 10; ++attempt) {
    std::string candidate = "ck_" + util::randomHex(6);
    if (fs::exists(checkpointPath(candidate))) continue;
    newId = candidate;
    break;
  }
  if (newId.empty()) {
    if (error) *error = "could not allocate a checkpoint id";
    return false;
  }
  ckpt.id = newId;
  std::vector<uint8_t> bytes = style::serializeCheckpoint(ckpt, error);
  if (bytes.empty()) return false;
  if (!writeFileAtomic(checkpointPath(newId), bytes.data(), bytes.size(), error)) return false;
  id = newId;
  return true;
}

bool Store::loadCheckpoint(const std::string& id, style::Checkpoint& out, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!validId(id)) {
    if (error) *error = "invalid checkpoint id";
    return false;
  }
  std::vector<uint8_t> bytes;
  if (!readFileBytes(checkpointPath(id), bytes, style::kMaxCheckpointBytes, error)) return false;
  return style::deserializeCheckpoint(bytes.data(), bytes.size(), out, error);
}

std::vector<CheckpointInfo> Store::listCheckpoints() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  std::vector<CheckpointInfo> out;
  std::error_code ec;
  fs::path dir = fs::path(dataDir_) / "checkpoints";
  if (!fs::exists(dir, ec)) return out;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".okck") continue;
    std::string id = entry.path().stem().string();
    if (!validId(id)) continue;
    std::vector<uint8_t> bytes;
    std::string err;
    if (!readFileBytes(entry.path().string(), bytes, style::kMaxCheckpointBytes, &err)) continue;
    std::string headerStr;
    if (!style::readCheckpointHeaderJson(bytes.data(), bytes.size(), headerStr, &err)) continue;
    try {
      json h = json::parse(headerStr);
      CheckpointInfo info;
      info.id = id;
      info.name = h.value("name", std::string("checkpoint"));
      info.createdAt = h.value("createdAt", std::string(""));
      info.notes = h.value("notes", std::string(""));
      if (h.contains("config")) {
        info.targetEpochs = h["config"].value("epochs", 0);
        info.hidden = h["config"].value("hidden", 0);
      }
      if (h.contains("state")) {
        info.epochsDone = h["state"].value("epochsDone", 0);
        info.stateEpochs = info.epochsDone;
        info.trainLoss = h["state"].value("trainLoss", 0.0);
        info.valAccuracy = h["state"].value("valAccuracy", 0.0);
      }
      if (h.contains("dataset")) {
        info.examples = h["dataset"].value("examples", 0);
        info.games = h["dataset"].value("games", 0);
        info.player = h["dataset"].value("player", std::string(""));
        info.datasetName = h["dataset"].value("name", std::string(""));
      }
      info.sizeBytes = bytes.size();
      out.push_back(std::move(info));
    } catch (...) {
      continue;
    }
  }
  std::sort(out.begin(), out.end(), [](const CheckpointInfo& a, const CheckpointInfo& b) {
    if (a.createdAt != b.createdAt) return a.createdAt > b.createdAt;
    return a.id < b.id;
  });
  return out;
}

bool Store::deleteCheckpoint(const std::string& id, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!validId(id)) {
    if (error) *error = "invalid checkpoint id";
    return false;
  }
  std::error_code ec;
  if (!fs::exists(checkpointPath(id), ec)) {
    if (error) *error = "checkpoint not found";
    return false;
  }
  if (!fs::remove(checkpointPath(id), ec)) {
    if (error) *error = "failed to delete checkpoint file";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Training history
// ---------------------------------------------------------------------------
void Store::saveHistoryLocked() {
  std::string err;
  writeTextAtomic((fs::path(dataDir_) / "training_history.json").string(), history_.dump(1), &err);
}

void Store::addTrainingHistory(TrainingHistoryEntry e) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  json arr = history_.value("entries", json::array());
  arr.push_back(json{{"id", e.id}, {"startedAt", e.startedAt}, {"finishedAt", e.finishedAt}, {"state", e.state},
                     {"modelId", e.modelId}, {"modelName", e.modelName}, {"player", e.player}, {"source", e.source},
                     {"datasetName", e.datasetName}, {"resumeCheckpointId", e.resumeCheckpointId}, {"games", e.games},
                     {"examples", e.examples}, {"epochsDone", e.epochsDone}, {"valAccuracy", e.valAccuracy},
                     {"valLoss", e.valLoss}, {"trainLoss", e.trainLoss}, {"error", e.error}});
  while (arr.size() > 200) arr.erase(arr.begin());
  history_ = json{{"entries", arr}};
  saveHistoryLocked();
}

std::vector<TrainingHistoryEntry> Store::trainingHistory() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  std::vector<TrainingHistoryEntry> out;
  if (!history_.contains("entries") || !history_["entries"].is_array()) return out;
  for (const auto& j : history_["entries"]) {
    TrainingHistoryEntry e;
    try {
      e.id = j.value("id", "");
      e.startedAt = j.value("startedAt", "");
      e.finishedAt = j.value("finishedAt", "");
      e.state = j.value("state", "");
      e.modelId = j.value("modelId", "");
      e.modelName = j.value("modelName", "");
      e.player = j.value("player", "");
      e.source = j.value("source", "");
      e.datasetName = j.value("datasetName", "");
      e.resumeCheckpointId = j.value("resumeCheckpointId", "");
      e.games = j.value("games", 0);
      e.examples = j.value("examples", 0);
      e.epochsDone = j.value("epochsDone", 0);
      e.valAccuracy = j.value("valAccuracy", 0.0);
      e.valLoss = j.value("valLoss", 0.0);
      e.trainLoss = j.value("trainLoss", 0.0);
      e.error = j.value("error", "");
    } catch (...) {
      continue;
    }
    out.push_back(std::move(e));
  }
  std::reverse(out.begin(), out.end());  // newest first
  return out;
}

// ---------------------------------------------------------------------------
// Completed-game statistics
// ---------------------------------------------------------------------------
void Store::saveStatsLocked() {
  std::string err;
  writeTextAtomic((fs::path(dataDir_) / "stats.json").string(), stats_.dump(1), &err);
}

bool Store::addCompletedGame(const json& record, std::string* error) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  json arr = stats_.value("games", json::array());
  arr.push_back(record);
  while (arr.size() > 500) arr.erase(arr.begin());
  stats_ = json{{"games", arr}};
  std::string err;
  writeTextAtomic((fs::path(dataDir_) / "stats.json").string(), stats_.dump(1), &err);
  if (!err.empty()) {
    if (error) *error = err;
    return false;
  }
  return true;
}

json Store::statsRecords() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return stats_.value("games", json::array());
}

bool Store::findGameRecord(const std::string& gameId, json& out) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  json arr = stats_.value("games", json::array());
  for (auto it = arr.rbegin(); it != arr.rend(); ++it) {
    if (it->value("gameId", std::string("")) == gameId) {
      out = *it;
      return true;
    }
  }
  return false;
}

}  // namespace app
