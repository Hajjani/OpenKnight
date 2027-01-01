// Player-style model: a small C++17 MLP that scores every legal move and is
// trained with supervised imitation learning (conditional softmax / listwise
// ranking over legal moves: the moves the player actually played are the
// targets). Training never calls Python or a cloud service.
//
// The style model is deliberately separate from Stockfish:
//   - Stockfish supplies legal moves (the only candidates the model can rank)
//     and optional position evaluation for move classification.
//   - The style model only says which legal move "looks like" the imitated
//     player, based on move/position features.
#pragma once

#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "style/features.hpp"

namespace style {

constexpr size_t kMaxModelBytes = 8u << 20;        // 8 MB
constexpr size_t kMaxCheckpointBytes = 64u << 20;  // 64 MB
constexpr int kMaxTrainingExamples = 25000;
constexpr int kMaxHidden = 128;

struct ModelMeta {
  std::string name;
  std::string player;
  std::string createdAt;
  std::string architecture = "mlp-ranking-softmax";
  std::string featureSpec = "openknight-move-features-v1";
  int inputDim = kFeatureDim;
  int hidden = 48;
  int trainingGames = 0;
  int trainingExamples = 0;
  int epochs = 0;
  double trainLoss = 0;
  double valLoss = 0;
  double trainAccuracy = 0;
  double valAccuracy = 0;
  std::string datasetName;
  std::string datasetSource;
  std::string filtersJson = "{}";
  std::string trainingSettingsJson = "{}";
  std::string notes;
};

struct StyleModel {
  ModelMeta meta;
  int inputDim = kFeatureDim;
  int hidden = 0;
  std::vector<float> W1;  // [hidden * inputDim]
  std::vector<float> b1;  // [hidden]
  std::vector<float> w2;  // [hidden]
  float b2 = 0.0f;

  bool wellFormed() const;
  size_t paramCount() const { return W1.size() + b1.size() + w2.size() + 1; }
  // Raw score for one candidate move.
  float score(const Features& f) const;
};

struct TrainConfig {
  int epochs = 12;
  int hidden = 48;
  double learningRate = 0.003;
  int batchSize = 64;
  double l2 = 1e-4;
  double valSplit = 0.15;
  uint64_t seed = 1337;
  int checkpointEveryEpochs = 1;
};

// Returns an error message when a field is out of range; empty string if valid.
std::string validateTrainConfig(const TrainConfig& cfg);

struct AdamState {
  std::vector<float> mW1, vW1, mb1, vb1, mw2, vw2;
  float mb2 = 0.0f, vb2 = 0.0f;
  int64_t step = 0;
  void reset(const StyleModel& model);
  bool compatible(const StyleModel& model) const;
};

struct Example {
  std::string fen;
  std::vector<uint16_t> legalMoves;  // compact encoded moves (rules::encodeMove)
  uint16_t target = 0;               // index into legalMoves
  uint8_t playerColor = 0;           // 0 white, 1 black (imitated player)
};

struct TrainState {
  int epochsDone = 0;
  int64_t globalStep = 0;
  double trainLoss = 0;
  double valLoss = 0;
  double trainAccuracy = 0;
  double valAccuracy = 0;
  int examplesTrained = 0;
};

struct EpochMetrics {
  bool ok = false;
  bool cancelled = false;
  double trainLoss = 0;
  double valLoss = 0;
  double trainAccuracy = 0;
  double valAccuracy = 0;
  int trainSeen = 0;
  int valSeen = 0;
  std::string error;
};

// Supervised imitation trainer. Features for every (example, legal move) are
// precomputed once; each epoch performs mini-batch Adam updates on the
// conditional softmax cross-entropy loss.
class Trainer {
 public:
  Trainer(const TrainConfig& cfg, const std::vector<Example>& examples, std::string* error);

  bool valid() const { return valid_; }
  int trainCount() const { return static_cast<int>(trainIdx_.size()); }
  int valCount() const { return static_cast<int>(valIdx_.size()); }
  int totalExamples() const { return static_cast<int>(feats_.size()); }

  // Deterministically initialises a fresh model using cfg.seed.
  void initFresh(StyleModel& model, AdamState& adam) const;

  EpochMetrics trainEpoch(StyleModel& model, AdamState& adam, int epoch,
                          const std::function<bool()>& cancelled,
                          const std::function<void(int)>& onProgress);

 private:
  TrainConfig cfg_;
  std::vector<std::vector<Features>> feats_;
  std::vector<uint16_t> targetIdx_;
  std::vector<int> trainIdx_;
  std::vector<int> valIdx_;
  bool valid_ = false;
};

struct ClassificationThresholds {
  double best = 0.5;       // win% loss below this is "Best" (when not the top engine move)
  double great = 2.0;      // [best, great) -> Great
  double good = 5.0;       // [great, good) -> Good
  double inaccuracy = 10.0;  // [good, inaccuracy) -> Inaccuracy
  double mistake = 20.0;   // [inaccuracy, mistake) -> Mistake ; >= mistake -> Blunder
  double brilliant = 2.0;  // max win% loss for a sacrifice to be "Brilliant"
};

// Loads a model file (.oknm). Format documented in docs/FILE_FORMATS.md.
std::vector<uint8_t> serializeModel(const StyleModel& model, std::string* error);
bool deserializeModel(const uint8_t* data, size_t size, StyleModel& out, std::string* error);

struct Checkpoint {
  std::string id;
  std::string name;
  std::string createdAt;
  std::string notes;
  TrainConfig config;
  TrainState state;
  StyleModel model;
  AdamState adam;
  std::vector<Example> examples;
  std::string datasetName;
  std::string datasetSource;
  std::string filtersJson = "{}";
  std::string player;
  int datasetGames = 0;
};

// Serializes a self-contained checkpoint (.okck): model + Adam state + dataset
// + progress, so training can be resumed after a restart.
std::vector<uint8_t> serializeCheckpoint(const Checkpoint& ckpt, std::string* error);
bool deserializeCheckpoint(const uint8_t* data, size_t size, Checkpoint& out, std::string* error);
// Reads only the JSON header (used for listings / previews).
bool readCheckpointHeaderJson(const uint8_t* data, size_t size, std::string& headerJson, std::string* error);

// Model metadata JSON helpers (also embedded in .oknm / .okck headers).
std::string modelMetaToHeaderJson(const ModelMeta& meta, const TrainConfig* cfg = nullptr);
ModelMeta modelMetaFromHeaderJson(const std::string& headerJson, TrainConfig* cfgOut, std::string* error);

// Inference helpers.
std::vector<float> scoreMoves(const StyleModel& model, const std::string& fen, const std::vector<std::string>& legalMoves,
                              int playerColor);
// Softmax over move scores divided by temperature, then sample. With
// temperature <= 0.02 picks the argmax (ties broken uniformly at random).
int chooseMoveIndex(const std::vector<float>& scores, double temperature, std::mt19937_64& rng);

}  // namespace style
