// Training job orchestration: POST /api/training/start and the background
// training worker (build supervised examples from replays, train the C++ style
// model with Adam, save checkpoints and the final .oknm model).
#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <mutex>

#include "server/api.hpp"
#include "util/util.hpp"

using json = nlohmann::json;

namespace server {

struct TrainingContext {
  bool resume = false;
  style::Checkpoint ckpt;
  data::Dataset dataset;
  style::TrainConfig cfg;
  int additionalEpochs = 0;
  int startEpoch = 0;
  std::string modelName;
  std::string player;
  std::string datasetName;
  std::string datasetSource;
  std::string filtersJson = "{}";
  int datasetGames = 0;
  int totalExamples = 0;
  json sourceInfo = json::object();
};

namespace {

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

double round4(double v) { return std::round(v * 10000.0) / 10000.0; }

std::string trimCopy(std::string s) {
  auto notSpace = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
  s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
  return s;
}

json trainCfgJson(const style::TrainConfig& c) {
  return json{{"epochs", c.epochs},       {"hidden", c.hidden},       {"learningRate", c.learningRate},
              {"batchSize", c.batchSize}, {"l2", c.l2},               {"valSplit", c.valSplit},
              {"seed", c.seed},           {"checkpointEveryEpochs", c.checkpointEveryEpochs}};
}

bool applyTrainSettings(const json& s, style::TrainConfig& cfg, std::string& err) {
  if (s.is_null()) return true;
  if (!s.is_object()) {
    err = "settings must be an object";
    return false;
  }
  auto getInt = [&](const char* key, long long lo, long long hi, long long& out) -> bool {
    if (!s.contains(key)) return true;
    if (!s[key].is_number_integer() && !s[key].is_number_unsigned()) {
      err = std::string("settings.") + key + " must be an integer";
      return false;
    }
    long long v = s[key].get<long long>();
    if (v < lo || v > hi) {
      err = std::string("settings.") + key + " must be between " + std::to_string(lo) + " and " + std::to_string(hi);
      return false;
    }
    out = v;
    return true;
  };
  auto getDouble = [&](const char* key, double& out) -> bool {
    if (!s.contains(key)) return true;
    if (!s[key].is_number()) {
      err = std::string("settings.") + key + " must be a number";
      return false;
    }
    out = s[key].get<double>();
    return true;
  };
  long long iv = 0;
  iv = cfg.epochs;
  if (!getInt("epochs", 1, 200, iv)) return false;
  cfg.epochs = static_cast<int>(iv);
  iv = cfg.hidden;
  if (!getInt("hidden", 8, style::kMaxHidden, iv)) return false;
  cfg.hidden = static_cast<int>(iv);
  iv = cfg.batchSize;
  if (!getInt("batchSize", 4, 512, iv)) return false;
  cfg.batchSize = static_cast<int>(iv);
  iv = cfg.checkpointEveryEpochs;
  if (!getInt("checkpointEveryEpochs", 1, 50, iv)) return false;
  cfg.checkpointEveryEpochs = static_cast<int>(iv);
  if (s.contains("seed")) {
    if (!s["seed"].is_number_integer() && !s["seed"].is_number_unsigned()) {
      err = "settings.seed must be an integer";
      return false;
    }
    long long seed = s["seed"].get<long long>();
    if (seed < 0 || seed > 4294967295LL) {
      err = "settings.seed must be between 0 and 4294967295";
      return false;
    }
    cfg.seed = static_cast<uint64_t>(seed);
  }
  if (!getDouble("learningRate", cfg.learningRate)) return false;
  if (!getDouble("l2", cfg.l2)) return false;
  if (!getDouble("valSplit", cfg.valSplit)) return false;
  std::string cerr = style::validateTrainConfig(cfg);
  if (!cerr.empty()) {
    err = "Invalid training settings: " + cerr;
    return false;
  }
  return true;
}

}  // namespace

void ApiServer::handleTrainingStart(const httplib::Request& req, httplib::Response& res) {
  json body;
  std::string err;
  if (!parseJsonBody(req, body, err)) return setError(res, 400, err);

  auto ctx = std::make_shared<TrainingContext>();
  if (body.contains("modelName")) {
    if (!body["modelName"].is_string()) return setError(res, 400, "modelName must be a string");
    std::string n = trimCopy(body["modelName"].get<std::string>());
    if (n.size() > 80) return setError(res, 400, "modelName must be at most 80 characters");
    ctx->modelName = n;
  }
  json settings = body.contains("settings") ? body["settings"] : json::object();
  if (!settings.is_object()) return setError(res, 400, "settings must be an object");

  std::string resumeId;
  if (body.contains("resumeCheckpointId") && !body["resumeCheckpointId"].is_null()) {
    if (!body["resumeCheckpointId"].is_string()) return setError(res, 400, "resumeCheckpointId must be a string");
    resumeId = body["resumeCheckpointId"].get<std::string>();
  }

  if (!resumeId.empty()) {
    if (!app::Store::validId(resumeId)) return setError(res, 400, "Invalid resumeCheckpointId.");
    style::Checkpoint ckpt;
    std::string lerr;
    if (!store_->loadCheckpoint(resumeId, ckpt, &lerr)) {
      return setError(res, 404, "Could not load checkpoint '" + resumeId + "': " + lerr);
    }
    if (ckpt.state.epochsDone < 0 || ckpt.examples.size() < 4) {
      return setError(res, 400, "Checkpoint does not contain a usable training state.");
    }
    style::TrainConfig cfg = ckpt.config;
    json s = settings;
    int requestedEpochs = 0;
    if (s.contains("hidden")) {
      if (!s["hidden"].is_number_integer() || s["hidden"].get<int>() != ckpt.model.hidden) {
        return setError(res, 400, "settings.hidden cannot be changed when resuming a checkpoint (checkpoint hidden size is " +
                                     std::to_string(ckpt.model.hidden) + ").");
      }
      s.erase("hidden");
    }
    if (s.contains("epochs")) {
      if (!s["epochs"].is_number_integer()) return setError(res, 400, "settings.epochs must be an integer");
      requestedEpochs = s["epochs"].get<int>();
    }
    std::string serr;
    if (!applyTrainSettings(s, cfg, serr)) return setError(res, 400, serr);
    int additional = 0;
    if (body.contains("additionalEpochs")) {
      if (!body["additionalEpochs"].is_number_integer()) return setError(res, 400, "additionalEpochs must be an integer");
      additional = body["additionalEpochs"].get<int>();
    } else {
      additional = requestedEpochs > 0 ? requestedEpochs : 4;
    }
    int done = ckpt.state.epochsDone;
    if (additional < 1 || additional > 200) return setError(res, 400, "additionalEpochs must be between 1 and 200.");
    if (done + additional > 200) {
      return setError(res, 400, "Total epochs (" + std::to_string(done + additional) +
                                    ") would exceed the maximum of 200; at most " + std::to_string(200 - done) +
                                    " additional epoch(s) are possible from this checkpoint.");
    }
    cfg.epochs = done + additional;
    std::string verr = style::validateTrainConfig(cfg);
    if (!verr.empty()) return setError(res, 400, "Invalid training settings: " + verr);
    ctx->resume = true;
    ctx->ckpt = std::move(ckpt);
    ctx->cfg = cfg;
    ctx->additionalEpochs = additional;
    ctx->startEpoch = done;
    ctx->player = ctx->ckpt.player;
    ctx->datasetName = ctx->ckpt.datasetName;
    ctx->datasetSource = ctx->ckpt.datasetSource;
    ctx->filtersJson = ctx->ckpt.filtersJson;
    ctx->datasetGames = ctx->ckpt.datasetGames;
    ctx->totalExamples = static_cast<int>(ctx->ckpt.examples.size());
    ctx->sourceInfo = json{{"type", "checkpoint"}, {"id", ctx->ckpt.id}, {"examples", ctx->totalExamples}};
  } else {
    style::TrainConfig cfg;
    std::string serr;
    if (!applyTrainSettings(settings, cfg, serr)) return setError(res, 400, serr);
    if (!body.contains("source") || !body["source"].is_object()) {
      return setError(res, 400, "source is required, e.g. {\"type\":\"sample\"} or {\"type\":\"dataset\",\"id\":\"ds_...\"}");
    }
    const json& src = body["source"];
    std::string stype = src.value("type", std::string(""));
    std::string sid = src.value("id", std::string(""));
    data::Dataset ds;
    if (stype == "sample") {
      std::string lerr;
      if (!loadSampleDataset(ds, &lerr)) return setError(res, 500, lerr);
    } else if (stype == "dataset") {
      if (!app::Store::validId(sid)) return setError(res, 400, "Invalid dataset id.");
      std::string lerr;
      if (!store_->loadDataset(sid, ds, &lerr)) return setError(res, 404, "Could not load dataset: " + lerr);
    } else if (stype == "fetched") {
      if (!app::Store::validId(sid)) return setError(res, 400, "Invalid fetchId.");
      std::lock_guard<std::mutex> lock(fetchedMu_);
      auto it = fetched_.find(sid);
      if (it == fetched_.end()) {
        return setError(res, 404, "Fetched dataset not found (temporary downloads are lost on server restart; save it as a dataset to keep it).");
      }
      ds = it->second.dataset;
    } else {
      return setError(res, 400, "source.type must be one of: fetched, dataset, sample");
    }
    if (ds.games.empty()) return setError(res, 400, "Dataset contains no games.");
    if (ds.player.empty()) {
      return setError(res, 400, "Dataset has no player name, so a player style cannot be identified. Use a dataset created for a Chess.com user, the sample dataset, or edit the dataset JSON.");
    }
    ctx->dataset = std::move(ds);
    ctx->cfg = cfg;
    ctx->player = ctx->dataset.player;
    ctx->datasetName = ctx->dataset.name;
    ctx->datasetSource = ctx->dataset.source;
    ctx->filtersJson = ctx->dataset.filters.dump();
    ctx->datasetGames = static_cast<int>(ctx->dataset.games.size());
    ctx->sourceInfo = json{{"type", stype}, {"id", stype == "sample" ? std::string("sample") : sid}};
  }

  {
    std::lock_guard<std::mutex> lock(trainingMu_);
    if (trainingActive_) {
      return setError(res, 409, "A training job is already running. Wait for it to finish or cancel it before starting another.");
    }
    if (!engine_->available()) {
      return setError(res, 503, "Stockfish is not available; training needs it to produce legal move lists. " + engine_->lastError());
    }
    trainingActive_ = true;
  }

  auto job = jobs_->create("training");
  jobs_->patch(job->id, {{"phase", "queued"},
                         {"message", "Training job queued..."},
                         {"epochs", ctx->cfg.epochs},
                         {"startEpoch", ctx->startEpoch},
                         {"epoch", ctx->startEpoch},
                         {"hidden", ctx->cfg.hidden},
                         {"resume", ctx->resume},
                         {"examples", ctx->totalExamples},
                         {"player", ctx->player},
                         {"modelName", ctx->modelName.empty() ? ("Style of " + ctx->player) : ctx->modelName}});
  std::string jobId = job->id;
  int targetEpochs = ctx->cfg.epochs;
  int startEpoch = ctx->startEpoch;
  bool resume = ctx->resume;
  launch([this, job, ctx]() { runTrainingJob(job, ctx); });
  setJson(res, json{{"jobId", jobId}, {"state", "running"}, {"epochs", targetEpochs}, {"startEpoch", startEpoch}, {"resume", resume}}, 202);
}

void ApiServer::runTrainingJob(std::shared_ptr<Job> job, std::shared_ptr<TrainingContext> ctx) {
  const std::string jobId = job->id;
  const std::string startedAt = util::nowIso8601();
  int finalEpochsDone = ctx->startEpoch;
  int finalExamples = ctx->totalExamples;
  double lastTrainLoss = 0.0, lastValLoss = 0.0, lastTrainAcc = 0.0, lastValAcc = 0.0;
  json checkpoints = json::array();
  std::string modelId;
  const std::string historyModelName = ctx->modelName.empty() ? ("Style of " + ctx->player) : ctx->modelName;

  struct ActiveGuard {
    std::mutex* mu;
    bool* flag;
    ~ActiveGuard() {
      std::lock_guard<std::mutex> lock(*mu);
      *flag = false;
    }
  } guard{&trainingMu_, &trainingActive_};

  auto addHistory = [&](const std::string& state, const std::string& errMsg) {
    app::TrainingHistoryEntry h;
    h.id = "th_" + util::randomHex(6);
    h.startedAt = startedAt;
    h.finishedAt = util::nowIso8601();
    h.state = state;
    h.modelId = modelId;
    h.modelName = historyModelName;
    h.player = ctx->player;
    h.source = ctx->datasetSource;
    h.datasetName = ctx->datasetName;
    h.resumeCheckpointId = ctx->resume ? ctx->ckpt.id : "";
    h.games = ctx->datasetGames;
    h.examples = finalExamples;
    h.epochsDone = finalEpochsDone;
    h.valAccuracy = lastValAcc;
    h.valLoss = lastValLoss;
    h.trainLoss = lastTrainLoss;
    h.error = errMsg;
    store_->addTrainingHistory(h);
  };

  auto failJob = [&](const std::string& msg) {
    jobs_->finish(jobId, "failed",
                  json{{"error", msg}, {"epochsDone", finalEpochsDone}, {"examples", finalExamples}, {"checkpoints", checkpoints}},
                  msg);
    addHistory("failed", msg);
  };

  try {
    if (!engine_->available()) {
      failJob("Stockfish is not available; training needs it to produce legal move lists. " + engine_->lastError());
      return;
    }
    jobs_->patch(jobId, {{"startedAt", startedAt}});

    // ---------------- 1. Training positions ----------------
    std::vector<style::Example> examples;
    if (ctx->resume) {
      examples = ctx->ckpt.examples;
      finalExamples = static_cast<int>(examples.size());
      jobs_->patch(jobId, {{"phase", "building-examples"},
                           {"message", "Loaded " + std::to_string(finalExamples) + " training positions from checkpoint."},
                           {"progress", 25.0},
                           {"examples", finalExamples},
                           {"positions", finalExamples}});
    } else {
      jobs_->patch(jobId, {{"phase", "building-examples"},
                           {"message", "Replaying games through Stockfish to build supervised training positions..."},
                           {"progress", 0.0},
                           {"gamesProcessed", 0},
                           {"gamesTotal", static_cast<int>(ctx->dataset.games.size())},
                           {"examples", 0},
                           {"positions", 0}});
      auto build = data::buildExamples(
          ctx->dataset, *engine_, style::kMaxTrainingExamples,
          [this, jobId, job](int done, int total, int exCount) {
            double frac = total > 0 ? static_cast<double>(done) / total : 1.0;
            jobs_->patch(jobId, {{"gamesProcessed", done},
                                 {"gamesTotal", total},
                                 {"examples", exCount},
                                 {"positions", exCount},
                                 {"progress", std::round(frac * 250.0) / 10.0}});
            return !job->cancelFlag->load();
          });
      for (const auto& e : build.errors) jobs_->addError(jobId, e);
      if (build.cancelled || job->cancelFlag->load()) {
        jobs_->finish(jobId, "cancelled",
                      json{{"error", "Cancelled by user."}, {"epochsDone", finalEpochsDone}, {"checkpoints", checkpoints}},
                      "Training cancelled before any epoch ran.");
        addHistory("cancelled", "Cancelled by user.");
        return;
      }
      if (!build.ok) {
        failJob(build.errors.empty() ? "Failed to build training positions." : build.errors.front());
        return;
      }
      examples = std::move(build.examples);
      finalExamples = static_cast<int>(examples.size());
      if (build.gamesUsed > 0) ctx->datasetGames = build.gamesUsed;
      jobs_->patch(jobId, {{"examples", finalExamples},
                           {"positions", finalExamples},
                           {"gamesUsed", build.gamesUsed},
                           {"gamesWithoutPlayerMoves", build.gamesWithoutPlayerMoves},
                           {"truncated", build.truncated},
                           {"progress", 25.0}});
      if (finalExamples < 4) {
        failJob("Not enough usable training positions (" + std::to_string(finalExamples) +
                " found; need at least 4). Check that the dataset PGNs are valid and the player name is correct.");
        return;
      }
    }

    // ---------------- 2. Trainer & starting state ----------------
    std::string trainerErr;
    style::Trainer trainer(ctx->cfg, examples, &trainerErr);
    if (!trainer.valid()) {
      failJob("Trainer initialisation failed: " + trainerErr);
      return;
    }
    style::StyleModel model;
    style::AdamState adam;
    if (ctx->resume) {
      model = ctx->ckpt.model;
      adam = ctx->ckpt.adam;
      if (!model.wellFormed() || model.hidden != ctx->cfg.hidden) {
        failJob("Checkpoint model is incompatible with the requested training configuration.");
        return;
      }
      if (!adam.compatible(model)) {
        failJob("Checkpoint optimizer state is incompatible with its model.");
        return;
      }
    } else {
      trainer.initFresh(model, adam);
    }

    auto saveCheckpointAt = [&](int epoch) {
      style::Checkpoint ck;
      ck.name = historyModelName;
      ck.notes = "Automatic checkpoint at epoch " + std::to_string(epoch) + " of " + std::to_string(ctx->cfg.epochs) +
                 ". Resume via POST /api/training/start with resumeCheckpointId and additionalEpochs.";
      ck.config = ctx->cfg;
      ck.state.epochsDone = epoch;
      ck.state.globalStep = adam.step;
      ck.state.trainLoss = lastTrainLoss;
      ck.state.valLoss = lastValLoss;
      ck.state.trainAccuracy = lastTrainAcc;
      ck.state.valAccuracy = lastValAcc;
      ck.state.examplesTrained = finalExamples;
      ck.model = model;
      ck.adam = adam;
      ck.examples = examples;
      ck.datasetName = ctx->datasetName;
      ck.datasetSource = ctx->datasetSource;
      ck.filtersJson = ctx->filtersJson;
      ck.player = ctx->player;
      ck.datasetGames = ctx->datasetGames;
      std::string cid, cerr;
      if (!store_->saveCheckpoint(std::move(ck), cid, &cerr)) {
        jobs_->addError(jobId, "Checkpoint save failed at epoch " + std::to_string(epoch) + ": " + cerr);
        return;
      }
      checkpoints.push_back(json{{"id", cid},
                                 {"epoch", epoch},
                                 {"valAccuracy", round4(lastValAcc)},
                                 {"valLoss", round4(lastValLoss)},
                                 {"createdAt", util::nowIso8601()}});
      jobs_->patch(jobId, {{"checkpoints", checkpoints}, {"lastCheckpointId", cid}});
    };

    // ---------------- 3. Epoch loop ----------------
    const int startEpoch = ctx->startEpoch;
    const int totalEpochs = ctx->cfg.epochs;
    const int runEpochs = std::max(1, totalEpochs - startEpoch);
    const int trainCount = std::max(1, trainer.trainCount());

    for (int epoch = startEpoch + 1; epoch <= totalEpochs; ++epoch) {
      if (job->cancelFlag->load()) {
        jobs_->finish(jobId, "cancelled",
                      json{{"error", "Cancelled by user."}, {"epochsDone", finalEpochsDone}, {"examples", finalExamples},
                           {"checkpoints", checkpoints}, {"lastCheckpointId", checkpoints.empty() ? json(nullptr) : checkpoints.back()["id"]}},
                      "Training cancelled at epoch " + std::to_string(epoch) + ".");
        addHistory("cancelled", "Cancelled by user at epoch " + std::to_string(epoch) + ".");
        return;
      }
      jobs_->patch(jobId, {{"phase", "training"},
                           {"message", "Training epoch " + std::to_string(epoch) + "/" + std::to_string(totalEpochs) +
                                           " (supervised imitation, conditional softmax)"},
                           {"epoch", epoch},
                           {"epochs", totalEpochs}});
      const int epochIndex = epoch - startEpoch - 1;
      auto onProgress = [this, jobId, epochIndex, runEpochs, trainCount](int seen) {
        double frac = std::min(1.0, static_cast<double>(seen) / trainCount);
        double prog = 25.0 + 75.0 * (static_cast<double>(epochIndex) + frac) / runEpochs;
        jobs_->patch(jobId, {{"progress", std::round(prog * 10.0) / 10.0}, {"trainSeen", seen}});
      };
      auto cancelled = [job]() { return job->cancelFlag->load(); };
      style::EpochMetrics m = trainer.trainEpoch(model, adam, epoch, cancelled, onProgress);
      if (m.cancelled) {
        jobs_->finish(jobId, "cancelled",
                      json{{"error", "Cancelled by user."}, {"epochsDone", finalEpochsDone}, {"examples", finalExamples},
                           {"checkpoints", checkpoints}, {"lastCheckpointId", checkpoints.empty() ? json(nullptr) : checkpoints.back()["id"]}},
                      "Training cancelled at epoch " + std::to_string(epoch) + ". Resume from the latest checkpoint in checkpoints.");
        addHistory("cancelled", "Cancelled by user at epoch " + std::to_string(epoch) + ".");
        return;
      }
      if (!m.ok) {
        failJob("Training failed at epoch " + std::to_string(epoch) + ": " + m.error);
        return;
      }
      finalEpochsDone = epoch;
      lastTrainLoss = m.trainLoss;
      lastValLoss = m.valLoss;
      lastTrainAcc = m.trainAccuracy;
      lastValAcc = m.valAccuracy;
      jobs_->patch(jobId, {{"epoch", epoch},
                           {"trainLoss", round4(m.trainLoss)},
                           {"valLoss", round4(m.valLoss)},
                           {"trainAccuracy", round4(m.trainAccuracy)},
                           {"valAccuracy", round4(m.valAccuracy)},
                           {"valSeen", m.valSeen},
                           {"trainSeen", m.trainSeen},
                           {"progress", std::round((25.0 + 75.0 * (epochIndex + 1) / runEpochs) * 10.0) / 10.0}});
      if (epoch % ctx->cfg.checkpointEveryEpochs == 0 || epoch == totalEpochs) saveCheckpointAt(epoch);
      if (job->cancelFlag->load()) {
        jobs_->finish(jobId, "cancelled",
                      json{{"error", "Cancelled by user."}, {"epochsDone", finalEpochsDone}, {"examples", finalExamples},
                           {"checkpoints", checkpoints}, {"lastCheckpointId", checkpoints.empty() ? json(nullptr) : checkpoints.back()["id"]}},
                      "Training cancelled after epoch " + std::to_string(epoch) + ".");
        addHistory("cancelled", "Cancelled by user after epoch " + std::to_string(epoch) + ".");
        return;
      }
    }

    // ---------------- 4. Save final model ----------------
    model.meta.name = historyModelName;
    model.meta.player = ctx->player;
    model.meta.createdAt = util::nowIso8601();
    model.meta.architecture = "mlp-ranking-softmax";
    model.meta.featureSpec = "openknight-move-features-v1";
    model.meta.inputDim = style::kFeatureDim;
    model.meta.hidden = ctx->cfg.hidden;
    model.meta.trainingGames = ctx->datasetGames;
    model.meta.trainingExamples = finalExamples;
    model.meta.epochs = totalEpochs;
    model.meta.trainLoss = lastTrainLoss;
    model.meta.valLoss = lastValLoss;
    model.meta.trainAccuracy = lastTrainAcc;
    model.meta.valAccuracy = lastValAcc;
    model.meta.datasetName = ctx->datasetName;
    model.meta.datasetSource = ctx->datasetSource;
    model.meta.filtersJson = ctx->filtersJson;
    model.meta.trainingSettingsJson = trainCfgJson(ctx->cfg).dump();
    model.meta.notes =
        "Supervised imitation learning (conditional softmax over Stockfish's legal moves). Targets are the moves the player "
        "actually played; no reinforcement learning and no engine evaluation is used as a training target.";
    std::string merr;
    if (!store_->addModel(model, modelId, &merr)) {
      failJob("Could not save model: " + merr);
      return;
    }
    json modelJson = findModelInfoJson(modelId);
    json result = {{"modelId", modelId},
                   {"model", modelJson},
                   {"epochs", totalEpochs},
                   {"epochsDone", finalEpochsDone},
                   {"examples", finalExamples},
                   {"games", ctx->datasetGames},
                   {"player", ctx->player},
                   {"metrics", {{"trainLoss", round4(lastTrainLoss)}, {"valLoss", round4(lastValLoss)},
                                {"trainAccuracy", round4(lastTrainAcc)}, {"valAccuracy", round4(lastValAcc)}}},
                   {"checkpoints", checkpoints},
                   {"dataset", {{"name", ctx->datasetName}, {"player", ctx->player}, {"source", ctx->datasetSource},
                                {"games", ctx->datasetGames}}},
                   {"resumedFrom", ctx->resume ? json(ctx->ckpt.id) : json(nullptr)},
                   {"source", ctx->sourceInfo},
                   {"errors", job->data.value("errors", json::array())}};
    jobs_->finish(jobId, "completed", result,
                  "Training completed: " + std::to_string(finalEpochsDone) + " epoch(s), " + std::to_string(finalExamples) +
                      " positions. Model " + modelId + " saved.");
    addHistory("completed", "");
  } catch (const std::exception& e) {
    failJob(std::string("Training failed: ") + e.what());
  } catch (...) {
    failJob("Training failed with an unknown error.");
  }
}

}  // namespace server
