#include "style/model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <nlohmann/json.hpp>

#include "engine/rules.hpp"
#include "util/util.hpp"

using json = nlohmann::json;

namespace style {

namespace {

constexpr const char* kModelMagic = "OKNM";
constexpr const char* kCheckpointMagic = "OKCK";
constexpr uint32_t kModelVersion = 1;
constexpr uint32_t kCheckpointVersion = 1;
constexpr double kAdamBeta1 = 0.9;
constexpr double kAdamBeta2 = 0.999;
constexpr double kAdamEps = 1e-8;

json trainConfigToJson(const TrainConfig& c) {
  return json{{"epochs", c.epochs},
              {"hidden", c.hidden},
              {"learningRate", c.learningRate},
              {"batchSize", c.batchSize},
              {"l2", c.l2},
              {"valSplit", c.valSplit},
              {"seed", c.seed},
              {"checkpointEveryEpochs", c.checkpointEveryEpochs}};
}

TrainConfig trainConfigFromJson(const json& j) {
  TrainConfig c;
  c.epochs = j.value("epochs", c.epochs);
  c.hidden = j.value("hidden", c.hidden);
  c.learningRate = j.value("learningRate", c.learningRate);
  c.batchSize = j.value("batchSize", c.batchSize);
  c.l2 = j.value("l2", c.l2);
  c.valSplit = j.value("valSplit", c.valSplit);
  c.seed = j.value("seed", c.seed);
  c.checkpointEveryEpochs = j.value("checkpointEveryEpochs", c.checkpointEveryEpochs);
  return c;
}

json trainStateToJson(const TrainState& s) {
  return json{{"epochsDone", s.epochsDone}, {"globalStep", s.globalStep}, {"trainLoss", s.trainLoss},
              {"valLoss", s.valLoss}, {"trainAccuracy", s.trainAccuracy}, {"valAccuracy", s.valAccuracy},
              {"examplesTrained", s.examplesTrained}};
}

TrainState trainStateFromJson(const json& j) {
  TrainState s;
  s.epochsDone = j.value("epochsDone", 0);
  s.globalStep = j.value("globalStep", static_cast<int64_t>(0));
  s.trainLoss = j.value("trainLoss", 0.0);
  s.valLoss = j.value("valLoss", 0.0);
  s.trainAccuracy = j.value("trainAccuracy", 0.0);
  s.valAccuracy = j.value("valAccuracy", 0.0);
  s.examplesTrained = j.value("examplesTrained", 0);
  return s;
}

json modelMetaToJson(const ModelMeta& m) {
  json filters = json::object();
  try {
    if (!m.filtersJson.empty()) filters = json::parse(m.filtersJson);
  } catch (...) {
    filters = json::object();
  }
  json trainingSettings = json::object();
  try {
    if (!m.trainingSettingsJson.empty()) trainingSettings = json::parse(m.trainingSettingsJson);
  } catch (...) {
    trainingSettings = json::object();
  }
  return json{{"name", m.name},
              {"player", m.player},
              {"createdAt", m.createdAt},
              {"architecture", m.architecture},
              {"featureSpec", m.featureSpec},
              {"inputDim", m.inputDim},
              {"hidden", m.hidden},
              {"trainingGames", m.trainingGames},
              {"trainingExamples", m.trainingExamples},
              {"epochs", m.epochs},
              {"trainLoss", m.trainLoss},
              {"valLoss", m.valLoss},
              {"trainAccuracy", m.trainAccuracy},
              {"valAccuracy", m.valAccuracy},
              {"datasetName", m.datasetName},
              {"datasetSource", m.datasetSource},
              {"filters", filters},
              {"trainingSettings", trainingSettings},
              {"notes", m.notes}};
}

ModelMeta modelMetaFromJson(const json& j) {
  ModelMeta m;
  m.name = j.value("name", std::string("model"));
  m.player = j.value("player", std::string(""));
  m.createdAt = j.value("createdAt", std::string(""));
  m.architecture = j.value("architecture", std::string("mlp-ranking-softmax"));
  m.featureSpec = j.value("featureSpec", std::string("openknight-move-features-v1"));
  m.inputDim = j.value("inputDim", kFeatureDim);
  m.hidden = j.value("hidden", 48);
  m.trainingGames = j.value("trainingGames", 0);
  m.trainingExamples = j.value("trainingExamples", 0);
  m.epochs = j.value("epochs", 0);
  m.trainLoss = j.value("trainLoss", 0.0);
  m.valLoss = j.value("valLoss", 0.0);
  m.trainAccuracy = j.value("trainAccuracy", 0.0);
  m.valAccuracy = j.value("valAccuracy", 0.0);
  m.datasetName = j.value("datasetName", std::string(""));
  m.datasetSource = j.value("datasetSource", std::string(""));
  m.notes = j.value("notes", std::string(""));
  if (j.contains("filters")) m.filtersJson = j["filters"].dump();
  if (j.contains("trainingSettings")) m.trainingSettingsJson = j["trainingSettings"].dump();
  return m;
}

bool allFinite(const std::vector<float>& v) {
  for (float f : v) {
    if (!std::isfinite(f)) return false;
  }
  return true;
}

void appendHeader(std::vector<uint8_t>& out, const char* magic, uint32_t version, const std::string& headerJson) {
  out.insert(out.end(), magic, magic + 4);
  util::appendU32(out, version);
  util::appendU32(out, static_cast<uint32_t>(headerJson.size()));
  out.insert(out.end(), headerJson.begin(), headerJson.end());
}

bool parseHeader(const uint8_t* data, size_t size, const char* magic, uint32_t expectedVersion, size_t maxHeader,
                 json& header, size_t& payloadOffset, std::string* error) {
  auto fail = [&](const std::string& msg) {
    if (error) *error = msg;
    return false;
  };
  if (size < 12) return fail("file is too small");
  if (std::memcmp(data, magic, 4) != 0) return fail("invalid file signature (wrong file type)");
  util::ByteReader r(data + 4, size - 4);
  uint32_t version = r.u32();
  uint32_t headerLen = r.u32();
  if (version != expectedVersion) return fail("unsupported format version " + std::to_string(version));
  if (headerLen == 0 || headerLen > maxHeader) return fail("invalid header length");
  if (size < 12 + headerLen + 8) return fail("file is truncated");
  std::string headerStr(reinterpret_cast<const char*>(data + 12), headerLen);
  try {
    header = json::parse(headerStr);
  } catch (const std::exception& e) {
    return fail(std::string("malformed header JSON: ") + e.what());
  }
  if (!header.is_object()) return fail("malformed header");
  payloadOffset = 12 + headerLen;
  return true;
}

void appendFloats(std::vector<uint8_t>& out, const std::vector<float>& v) {
  for (float f : v) util::appendF32(out, f);
}

void appendModelWeights(std::vector<uint8_t>& out, const StyleModel& m) {
  appendFloats(out, m.W1);
  appendFloats(out, m.b1);
  appendFloats(out, m.w2);
  util::appendF32(out, m.b2);
}

bool readModelWeights(util::ByteReader& r, StyleModel& m, std::string* error) {
  size_t H = static_cast<size_t>(m.hidden);
  size_t D = static_cast<size_t>(m.inputDim);
  m.W1 = r.floats(H * D);
  m.b1 = r.floats(H);
  m.w2 = r.floats(H);
  m.b2 = r.f32();
  if (!r.ok()) {
    if (error) *error = "model weights are truncated";
    return false;
  }
  if (!allFinite(m.W1) || !allFinite(m.b1) || !allFinite(m.w2) || !std::isfinite(m.b2)) {
    if (error) *error = "model contains non-finite weights";
    return false;
  }
  return true;
}

void appendFooter(std::vector<uint8_t>& out) {
  util::appendU64(out, util::fnv1a64(out.data(), out.size()));
}

bool verifyFooter(const uint8_t* data, size_t size, std::string* error) {
  if (size < 8) {
    if (error) *error = "file is truncated";
    return false;
  }
  util::ByteReader r(data + size - 8, 8);
  uint64_t stored = r.u64();
  uint64_t actual = util::fnv1a64(data, size - 8);
  if (stored != actual) {
    if (error) *error = "checksum mismatch (file is corrupted or was modified)";
    return false;
  }
  return true;
}

}  // namespace

std::string validateTrainConfig(const TrainConfig& c) {
  if (c.epochs < 1 || c.epochs > 200) return "epochs must be between 1 and 200";
  if (c.hidden < 8 || c.hidden > kMaxHidden) return "hidden size must be between 8 and 128";
  if (!(c.learningRate >= 1e-5 && c.learningRate <= 0.1)) return "learning rate must be between 0.00001 and 0.1";
  if (c.batchSize < 4 || c.batchSize > 512) return "batch size must be between 4 and 512";
  if (!(c.l2 >= 0 && c.l2 <= 0.1)) return "L2 must be between 0 and 0.1";
  if (!(c.valSplit >= 0 && c.valSplit <= 0.4)) return "validation split must be between 0 and 0.4";
  if (c.checkpointEveryEpochs < 1 || c.checkpointEveryEpochs > 50) return "checkpoint interval must be between 1 and 50";
  return "";
}

bool StyleModel::wellFormed() const {
  if (hidden <= 0 || hidden > 512) return false;
  if (inputDim != kFeatureDim) return false;
  size_t H = static_cast<size_t>(hidden), D = static_cast<size_t>(inputDim);
  if (W1.size() != H * D || b1.size() != H || w2.size() != H) return false;
  if (!std::isfinite(b2)) return false;
  return allFinite(W1) && allFinite(b1) && allFinite(w2);
}

float StyleModel::score(const Features& f) const {
  if (hidden <= 0) return 0.0f;
  const int D = inputDim;
  float s = b2;
  for (int j = 0; j < hidden; ++j) {
    const float* row = &W1[static_cast<size_t>(j) * D];
    float pre = b1[j];
    for (int k = 0; k < f.count; ++k) pre += row[f.idx[k]];
    if (pre > 0.0f) s += w2[j] * pre;
  }
  return s;
}

void AdamState::reset(const StyleModel& model) {
  size_t H = static_cast<size_t>(model.hidden), D = static_cast<size_t>(model.inputDim);
  mW1.assign(H * D, 0.0f);
  vW1.assign(H * D, 0.0f);
  mb1.assign(H, 0.0f);
  vb1.assign(H, 0.0f);
  mw2.assign(H, 0.0f);
  vw2.assign(H, 0.0f);
  mb2 = vb2 = 0.0f;
  step = 0;
}

bool AdamState::compatible(const StyleModel& model) const {
  size_t H = static_cast<size_t>(model.hidden), D = static_cast<size_t>(model.inputDim);
  return mW1.size() == H * D && vW1.size() == H * D && mb1.size() == H && vb1.size() == H &&
         mw2.size() == H && vw2.size() == H;
}

// ---------------------------------------------------------------------------
// Trainer
// ---------------------------------------------------------------------------
Trainer::Trainer(const TrainConfig& cfg, const std::vector<Example>& examples, std::string* error) : cfg_(cfg) {
  auto fail = [&](const std::string& msg) {
    if (error) *error = msg;
    valid_ = false;
  };
  std::string cfgErr = validateTrainConfig(cfg);
  if (!cfgErr.empty()) { fail(cfgErr); return; }
  int n = static_cast<int>(examples.size());
  if (n < 4) { fail("not enough training positions (need at least 4; more is strongly recommended)"); return; }
  if (n > kMaxTrainingExamples) { fail("too many training positions (limit is " + std::to_string(kMaxTrainingExamples) + ")"); return; }

  feats_.resize(n);
  targetIdx_.resize(n);
  for (int i = 0; i < n; ++i) {
    const Example& ex = examples[i];
    if (ex.fen.empty() || ex.fen.size() > 200) { fail("example " + std::to_string(i) + " has an invalid FEN"); return; }
    if (ex.legalMoves.empty() || ex.legalMoves.size() > 256) { fail("example " + std::to_string(i) + " has an invalid legal move list"); return; }
    if (ex.target >= ex.legalMoves.size()) { fail("example " + std::to_string(i) + " target is out of range"); return; }
    if (ex.playerColor > 1) { fail("example " + std::to_string(i) + " has an invalid player colour"); return; }
    std::vector<std::string> legalStr;
    legalStr.reserve(ex.legalMoves.size());
    for (uint16_t code : ex.legalMoves) {
      if (code == 0) { fail("example " + std::to_string(i) + " contains an invalid move encoding"); return; }
      legalStr.push_back(rules::decodeMove(code));
    }
    auto f = buildAllFeatures(ex.fen, legalStr, ex.playerColor);
    if (f.size() != ex.legalMoves.size()) { fail("example " + std::to_string(i) + " feature extraction failed"); return; }
    feats_[i] = std::move(f);
    targetIdx_[i] = ex.target;
  }

  std::vector<int> perm(n);
  for (int i = 0; i < n; ++i) perm[i] = i;
  std::mt19937_64 rng(cfg.seed ^ 0x51ed270b3f9a1c37ULL);
  std::shuffle(perm.begin(), perm.end(), rng);
  int valCount = 0;
  if (cfg.valSplit > 0 && n >= 8) {
    valCount = std::max(1, static_cast<int>(std::lround(n * cfg.valSplit)));
    valCount = std::min(valCount, n - 2);
  }
  valIdx_.assign(perm.begin(), perm.begin() + valCount);
  trainIdx_.assign(perm.begin() + valCount, perm.end());
  if (valIdx_.empty()) valIdx_ = trainIdx_;
  valid_ = true;
}

void Trainer::initFresh(StyleModel& model, AdamState& adam) const {
  model = StyleModel{};
  model.inputDim = kFeatureDim;
  model.hidden = cfg_.hidden;
  model.meta.inputDim = kFeatureDim;
  model.meta.hidden = cfg_.hidden;
  model.meta.architecture = "mlp-ranking-softmax";
  model.meta.featureSpec = "openknight-move-features-v1";
  model.meta.trainingSettingsJson = trainConfigToJson(cfg_).dump();
  size_t H = static_cast<size_t>(cfg_.hidden), D = kFeatureDim;
  model.W1.resize(H * D);
  model.b1.assign(H, 0.0f);
  model.w2.resize(H);
  model.b2 = 0.0f;
  std::mt19937 rng(static_cast<uint32_t>(cfg_.seed ^ 0x9e3779b9U));
  float lim1 = std::sqrt(6.0f / static_cast<float>(D + H));
  float lim2 = std::sqrt(6.0f / static_cast<float>(H + 1));
  std::uniform_real_distribution<float> u1(-lim1, lim1), u2(-lim2, lim2);
  for (float& w : model.W1) w = u1(rng);
  for (float& w : model.w2) w = u2(rng);
  adam.reset(model);
}

EpochMetrics Trainer::trainEpoch(StyleModel& model, AdamState& adam, int epoch,
                                 const std::function<bool()>& cancelled,
                                 const std::function<void(int)>& onProgress) {
  EpochMetrics out;
  if (!valid_ || !model.wellFormed() || !adam.compatible(model) || model.hidden != cfg_.hidden) {
    out.error = "trainer or model state is invalid";
    return out;
  }
  const int H = model.hidden;
  const int D = model.inputDim;
  const int batchSize = cfg_.batchSize;
  const double lr = cfg_.learningRate;
  const double l2 = cfg_.l2;

  std::vector<int> order = trainIdx_;
  std::mt19937_64 shuffleRng(cfg_.seed + 0x9e3779b97f4a7c15ULL * static_cast<uint64_t>(epoch + 1));
  std::shuffle(order.begin(), order.end(), shuffleRng);

  std::vector<float> gradW1(static_cast<size_t>(H) * D), gradB1(H), gradW2(H);
  float gradB2 = 0.0f;
  double lossSum = 0.0;
  int seen = 0, correct = 0;

  auto adamUpdate = [&](std::vector<float>& param, std::vector<float>& m, std::vector<float>& v,
                        const std::vector<float>& grad, bool applyL2, double b1c, double b2c) {
    for (size_t i = 0; i < param.size(); ++i) {
      double g = grad[i] + (applyL2 ? l2 * param[i] : 0.0);
      double mi = kAdamBeta1 * m[i] + (1.0 - kAdamBeta1) * g;
      double vi = kAdamBeta2 * v[i] + (1.0 - kAdamBeta2) * g * g;
      m[i] = static_cast<float>(mi);
      v[i] = static_cast<float>(vi);
      double mhat = mi / b1c;
      double vhat = vi / b2c;
      param[i] = static_cast<float>(param[i] - lr * mhat / (std::sqrt(vhat) + kAdamEps));
    }
  };

  for (size_t start = 0; start < order.size(); start += batchSize) {
    if (cancelled && cancelled()) {
      out.cancelled = true;
      out.error = "cancelled";
      return out;
    }
    int bLen = static_cast<int>(std::min<size_t>(batchSize, order.size() - start));
    std::fill(gradW1.begin(), gradW1.end(), 0.0f);
    std::fill(gradB1.begin(), gradB1.end(), 0.0f);
    std::fill(gradW2.begin(), gradW2.end(), 0.0f);
    gradB2 = 0.0f;

    for (int bi = 0; bi < bLen; ++bi) {
      int idx = order[start + bi];
      const auto& cand = feats_[idx];
      int nc = static_cast<int>(cand.size());
      // Example target lives on the parallel vector (not stored in feats_).
      // We recover it from the dataset-level target array passed via target_.
      uint16_t target = targetIdx_[idx];

      std::vector<float> scores(nc);
      float mx = -std::numeric_limits<float>::infinity();
      for (int c = 0; c < nc; ++c) {
        scores[c] = model.score(cand[c]);
        if (scores[c] > mx) mx = scores[c];
      }
      double sumExp = 0.0;
      for (int c = 0; c < nc; ++c) sumExp += std::exp(static_cast<double>(scores[c] - mx));
      std::vector<double> probs(nc);
      for (int c = 0; c < nc; ++c) probs[c] = std::exp(static_cast<double>(scores[c] - mx)) / sumExp;

      double pTarget = probs[target];
      lossSum += -std::log(std::max(pTarget, 1e-12));
      ++seen;
      int best = 0;
      for (int c = 1; c < nc; ++c) {
        if (scores[c] > scores[best]) best = c;
      }
      if (best == target) ++correct;

      for (int c = 0; c < nc; ++c) {
        double dScore = (probs[c] - (c == target ? 1.0 : 0.0)) / bLen;
        if (std::fabs(dScore) < 1e-12) continue;
        const Features& f = cand[c];
        std::array<float, kMaxHidden> preBuf{};
        std::array<float, kMaxHidden> hBuf{};
        for (int j = 0; j < H; ++j) {
          const float* row = &model.W1[static_cast<size_t>(j) * D];
          float pre = model.b1[j];
          for (int k = 0; k < f.count; ++k) pre += row[f.idx[k]];
          preBuf[j] = pre;
          hBuf[j] = pre > 0.0f ? pre : 0.0f;
          gradW2[j] += static_cast<float>(dScore * hBuf[j]);
        }
        gradB2 += static_cast<float>(dScore);
        for (int j = 0; j < H; ++j) {
          if (preBuf[j] <= 0.0f) continue;
          double dPre = dScore * model.w2[j];
          gradB1[j] += static_cast<float>(dPre);
          float* grow = &gradW1[static_cast<size_t>(j) * D];
          for (int k = 0; k < f.count; ++k) grow[f.idx[k]] += static_cast<float>(dPre);
        }
      }
    }

    ++adam.step;
    double b1c = 1.0 - std::pow(kAdamBeta1, static_cast<double>(adam.step));
    double b2c = 1.0 - std::pow(kAdamBeta2, static_cast<double>(adam.step));
    adamUpdate(model.W1, adam.mW1, adam.vW1, gradW1, true, b1c, b2c);
    adamUpdate(model.b1, adam.mb1, adam.vb1, gradB1, false, b1c, b2c);
    adamUpdate(model.w2, adam.mw2, adam.vw2, gradW2, true, b1c, b2c);
    {
      double g = gradB2;
      double mi = kAdamBeta1 * adam.mb2 + (1.0 - kAdamBeta1) * g;
      double vi = kAdamBeta2 * adam.vb2 + (1.0 - kAdamBeta2) * g * g;
      adam.mb2 = static_cast<float>(mi);
      adam.vb2 = static_cast<float>(vi);
      model.b2 = static_cast<float>(model.b2 - lr * (mi / b1c) / (std::sqrt(vi / b2c) + kAdamEps));
    }
    if (onProgress) onProgress(seen);
  }

  // Validation / evaluation pass with the updated weights.
  double valLoss = 0.0;
  int valSeen = 0, valCorrect = 0;
  for (int idx : valIdx_) {
    const auto& cand = feats_[idx];
    int nc = static_cast<int>(cand.size());
    std::vector<float> scores(nc);
    float mx = -std::numeric_limits<float>::infinity();
    for (int c = 0; c < nc; ++c) {
      scores[c] = model.score(cand[c]);
      if (scores[c] > mx) mx = scores[c];
    }
    double sumExp = 0.0;
    for (int c = 0; c < nc; ++c) sumExp += std::exp(static_cast<double>(scores[c] - mx));
    double pTarget = std::exp(static_cast<double>(scores[targetIdx_[idx]] - mx)) / sumExp;
    valLoss += -std::log(std::max(pTarget, 1e-12));
    ++valSeen;
    int best = 0;
    for (int c = 1; c < nc; ++c) {
      if (scores[c] > scores[best]) best = c;
    }
    if (best == targetIdx_[idx]) ++valCorrect;
  }

  out.ok = true;
  out.trainSeen = seen;
  out.valSeen = valSeen;
  out.trainLoss = seen > 0 ? lossSum / seen : 0.0;
  out.trainAccuracy = seen > 0 ? static_cast<double>(correct) / seen : 0.0;
  out.valLoss = valSeen > 0 ? valLoss / valSeen : 0.0;
  out.valAccuracy = valSeen > 0 ? static_cast<double>(valCorrect) / valSeen : 0.0;
  return out;
}

// ---------------------------------------------------------------------------
// Header / serialization helpers
// ---------------------------------------------------------------------------
std::string modelMetaToHeaderJson(const ModelMeta& meta, const TrainConfig* cfg) {
  json j;
  j["formatVersion"] = kModelVersion;
  j["kind"] = "openknight-model";
  j["meta"] = modelMetaToJson(meta);
  if (cfg) j["meta"]["trainingSettings"] = trainConfigToJson(*cfg);
  return j.dump();
}

ModelMeta modelMetaFromHeaderJson(const std::string& headerJson, TrainConfig* cfgOut, std::string* error) {
  try {
    json header = json::parse(headerJson);
    if (header.value("kind", std::string("")) != "openknight-model") {
      if (error) *error = "not an OpenKnight model header";
      return ModelMeta{};
    }
    const json& mj = header.at("meta");
    ModelMeta meta = modelMetaFromJson(mj);
    if (cfgOut && mj.contains("trainingSettings")) *cfgOut = trainConfigFromJson(mj["trainingSettings"]);
    return meta;
  } catch (const std::exception& e) {
    if (error) *error = std::string("malformed model metadata: ") + e.what();
    return ModelMeta{};
  }
}

std::vector<uint8_t> serializeModel(const StyleModel& model, std::string* error) {
  std::vector<uint8_t> out;
  if (!model.wellFormed()) {
    if (error) *error = "model is not well formed";
    return out;
  }
  // Keep the serialized metadata consistent with the actual tensor shapes.
  ModelMeta meta = model.meta;
  meta.inputDim = model.inputDim;
  meta.hidden = model.hidden;
  if (meta.architecture.empty()) meta.architecture = "mlp-ranking-softmax";
  if (meta.featureSpec.empty()) meta.featureSpec = "openknight-move-features-v1";
  std::string header = modelMetaToHeaderJson(meta);
  appendHeader(out, kModelMagic, kModelVersion, header);
  appendModelWeights(out, model);
  appendFooter(out);
  if (out.size() > kMaxModelBytes) {
    if (error) *error = "model file would exceed the 8 MB limit";
    out.clear();
  }
  return out;
}

bool deserializeModel(const uint8_t* data, size_t size, StyleModel& out, std::string* error) {
  if (size > kMaxModelBytes) {
    if (error) *error = "model file exceeds the 8 MB limit";
    return false;
  }
  json header;
  size_t payloadOffset = 0;
  if (!parseHeader(data, size, kModelMagic, kModelVersion, 1u << 20, header, payloadOffset, error)) return false;
  if (header.value("kind", std::string("")) != "openknight-model") {
    if (error) *error = "not an OpenKnight model file";
    return false;
  }
  if (header.value("formatVersion", 0) != static_cast<int>(kModelVersion)) {
    if (error) *error = "unsupported model format version in header";
    return false;
  }
  if (!verifyFooter(data, size, error)) return false;
  try {
    StyleModel m;
    m.meta = modelMetaFromJson(header.at("meta"));
    m.inputDim = m.meta.inputDim;
    m.hidden = m.meta.hidden;
    if (m.inputDim != kFeatureDim) {
      if (error) *error = "unsupported feature dimension " + std::to_string(m.inputDim);
      return false;
    }
    if (m.hidden <= 0 || m.hidden > 512) {
      if (error) *error = "invalid hidden layer size";
      return false;
    }
    size_t count = static_cast<size_t>(m.hidden) * m.inputDim + 2 * static_cast<size_t>(m.hidden) + 1;
    size_t expectedPayload = count * 4;
    size_t payloadBytes = size - 8 - payloadOffset;
    if (payloadBytes != expectedPayload) {
      if (error) *error = "model payload size does not match metadata";
      return false;
    }
    util::ByteReader r(data + payloadOffset, payloadBytes);
    if (!readModelWeights(r, m, error)) return false;
    if (!m.wellFormed()) {
      if (error) *error = "model failed validation";
      return false;
    }
    out = std::move(m);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = std::string("malformed model metadata: ") + e.what();
    return false;
  }
}

// ---------------------------------------------------------------------------
// Checkpoints
// ---------------------------------------------------------------------------
std::vector<uint8_t> serializeCheckpoint(const Checkpoint& ckpt, std::string* error) {
  std::vector<uint8_t> out;
  auto fail = [&](const std::string& msg) {
    if (error) *error = msg;
    out.clear();
    return out;
  };
  if (!ckpt.model.wellFormed()) return fail("checkpoint model is not well formed");
  if (!ckpt.adam.compatible(ckpt.model)) return fail("checkpoint optimizer state does not match model");
  const std::string cfgErr = validateTrainConfig(ckpt.config);
  if (!cfgErr.empty()) return fail("checkpoint has invalid training settings: " + cfgErr);
  if (ckpt.config.hidden != ckpt.model.hidden) {
    return fail("checkpoint model hidden size does not match its training settings");
  }
  if (ckpt.state.epochsDone < 0) return fail("checkpoint has a negative epoch count");
  if (ckpt.examples.size() > static_cast<size_t>(kMaxTrainingExamples)) return fail("checkpoint contains too many examples");
  if (ckpt.examples.empty()) return fail("checkpoint contains no training examples");

  json header;
  header["formatVersion"] = kCheckpointVersion;
  header["kind"] = "openknight-checkpoint";
  header["id"] = ckpt.id;
  header["name"] = ckpt.name;
  header["createdAt"] = ckpt.createdAt;
  header["notes"] = ckpt.notes;
  header["config"] = trainConfigToJson(ckpt.config);
  header["state"] = trainStateToJson(ckpt.state);
  ModelMeta meta = ckpt.model.meta;
  meta.inputDim = ckpt.model.inputDim;
  meta.hidden = ckpt.model.hidden;
  if (meta.architecture.empty()) meta.architecture = "mlp-ranking-softmax";
  if (meta.featureSpec.empty()) meta.featureSpec = "openknight-move-features-v1";
  json modelHeader = json::parse(modelMetaToHeaderJson(meta, &ckpt.config));
  header["model"] = modelHeader["meta"];
  json filters = json::object();
  try {
    if (!ckpt.filtersJson.empty()) filters = json::parse(ckpt.filtersJson);
  } catch (...) {
    filters = json::object();
  }
  header["dataset"] = json{{"name", ckpt.datasetName}, {"source", ckpt.datasetSource}, {"player", ckpt.player},
                           {"filters", filters}, {"games", ckpt.datasetGames},
                           {"examples", ckpt.examples.size()}};
  std::string headerStr = header.dump();
  appendHeader(out, kCheckpointMagic, kCheckpointVersion, headerStr);

  appendModelWeights(out, ckpt.model);
  appendFloats(out, ckpt.adam.mW1);
  appendFloats(out, ckpt.adam.vW1);
  appendFloats(out, ckpt.adam.mb1);
  appendFloats(out, ckpt.adam.vb1);
  appendFloats(out, ckpt.adam.mw2);
  appendFloats(out, ckpt.adam.vw2);
  util::appendF32(out, ckpt.adam.mb2);
  util::appendF32(out, ckpt.adam.vb2);
  util::appendI64(out, ckpt.adam.step);

  util::appendString(out, ckpt.player, 256);
  util::appendString(out, ckpt.datasetName, 512);
  util::appendString(out, ckpt.datasetSource, 256);
  util::appendString(out, ckpt.filtersJson, 1u << 18);
  util::appendU32(out, static_cast<uint32_t>(std::max(0, ckpt.datasetGames)));
  util::appendU32(out, static_cast<uint32_t>(ckpt.examples.size()));
  for (const Example& ex : ckpt.examples) {
    if (ex.fen.size() > 200 || ex.legalMoves.empty() || ex.legalMoves.size() > 256 || ex.target >= ex.legalMoves.size() ||
        ex.playerColor > 1) {
      return fail("checkpoint contains an invalid training example");
    }
    util::appendU8(out, ex.playerColor);
    util::appendU16(out, ex.target);
    util::appendU16(out, static_cast<uint16_t>(ex.legalMoves.size()));
    for (uint16_t m : ex.legalMoves) util::appendU16(out, m);
    util::appendString(out, ex.fen, 200);
  }
  appendFooter(out);
  if (out.size() > kMaxCheckpointBytes) return fail("checkpoint would exceed the 64 MB limit");
  return out;
}

bool readCheckpointHeaderJson(const uint8_t* data, size_t size, std::string& headerJson, std::string* error) {
  json header;
  size_t payloadOffset = 0;
  if (!parseHeader(data, size, kCheckpointMagic, kCheckpointVersion, 4u << 20, header, payloadOffset, error)) return false;
  if (header.value("kind", std::string("")) != "openknight-checkpoint") {
    if (error) *error = "not an OpenKnight checkpoint";
    return false;
  }
  headerJson = header.dump();
  return true;
}

bool deserializeCheckpoint(const uint8_t* data, size_t size, Checkpoint& out, std::string* error) {
  if (size > kMaxCheckpointBytes) {
    if (error) *error = "checkpoint exceeds the 64 MB limit";
    return false;
  }
  json header;
  size_t payloadOffset = 0;
  if (!parseHeader(data, size, kCheckpointMagic, kCheckpointVersion, 4u << 20, header, payloadOffset, error)) return false;
  if (header.value("kind", std::string("")) != "openknight-checkpoint") {
    if (error) *error = "not an OpenKnight checkpoint";
    return false;
  }
  if (!verifyFooter(data, size, error)) return false;
  try {
    Checkpoint c;
    c.id = header.value("id", std::string(""));
    c.name = header.value("name", std::string("checkpoint"));
    c.createdAt = header.value("createdAt", std::string(""));
    c.notes = header.value("notes", std::string(""));
    c.config = trainConfigFromJson(header.at("config"));
    c.state = trainStateFromJson(header.at("state"));
    if (!validateTrainConfig(c.config).empty()) {
      if (error) *error = "checkpoint has invalid training settings: " + validateTrainConfig(c.config);
      return false;
    }
    const json& mj = header.at("model");
    c.model.meta = modelMetaFromJson(mj);
    c.model.inputDim = c.model.meta.inputDim;
    c.model.hidden = c.model.meta.hidden;
    if (c.model.inputDim != kFeatureDim) {
      if (error) *error = "unsupported feature dimension in checkpoint";
      return false;
    }
    if (c.model.hidden != c.config.hidden) {
      if (error) *error = "checkpoint hidden size does not match training settings";
      return false;
    }
    size_t expectedExamples = header.at("dataset").value("examples", static_cast<size_t>(0));
    if (expectedExamples == 0 || expectedExamples > static_cast<size_t>(kMaxTrainingExamples)) {
      if (error) *error = "checkpoint has an invalid example count";
      return false;
    }
    // Everything except the 8-byte footer is read by the ByteReader.
    util::ByteReader r(data + payloadOffset, size - 8 - payloadOffset);
    if (!readModelWeights(r, c.model, error)) return false;
    size_t H = static_cast<size_t>(c.model.hidden), D = kFeatureDim;
    c.adam.mW1 = r.floats(H * D);
    c.adam.vW1 = r.floats(H * D);
    c.adam.mb1 = r.floats(H);
    c.adam.vb1 = r.floats(H);
    c.adam.mw2 = r.floats(H);
    c.adam.vw2 = r.floats(H);
    c.adam.mb2 = r.f32();
    c.adam.vb2 = r.f32();
    c.adam.step = r.i64();
    if (!r.ok() || !allFinite(c.adam.mW1) || !allFinite(c.adam.vW1) || !allFinite(c.adam.mb1) ||
        !allFinite(c.adam.vb1) || !allFinite(c.adam.mw2) || !allFinite(c.adam.vw2) || !std::isfinite(c.adam.mb2) ||
        !std::isfinite(c.adam.vb2) || c.adam.step < 0) {
      if (error) *error = "checkpoint optimizer state is invalid or truncated";
      return false;
    }
    c.player = r.str(256);
    c.datasetName = r.str(512);
    c.datasetSource = r.str(256);
    c.filtersJson = r.str(1u << 18);
    c.datasetGames = static_cast<int>(r.u32());
    uint32_t exampleCount = r.u32();
    if (!r.ok() || exampleCount != expectedExamples) {
      if (error) *error = "checkpoint dataset is truncated or inconsistent";
      return false;
    }
    c.examples.reserve(exampleCount);
    for (uint32_t i = 0; i < exampleCount && r.ok(); ++i) {
      Example ex;
      ex.playerColor = r.u8();
      ex.target = r.u16();
      uint16_t legalCount = r.u16();
      if (legalCount == 0 || legalCount > 256 || ex.target >= legalCount || ex.playerColor > 1) {
        if (error) *error = "checkpoint contains an invalid training example";
        return false;
      }
      ex.legalMoves.resize(legalCount);
      for (uint16_t k = 0; k < legalCount; ++k) ex.legalMoves[k] = r.u16();
      ex.fen = r.str(200);
      if (ex.fen.empty()) {
        if (error) *error = "checkpoint contains an empty FEN";
        return false;
      }
      c.examples.push_back(std::move(ex));
    }
    if (!r.ok() || r.remaining() != 0) {
      if (error) *error = "checkpoint payload size mismatch";
      return false;
    }
    if (!c.model.wellFormed()) {
      if (error) *error = "checkpoint model failed validation";
      return false;
    }
    out = std::move(c);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = std::string("malformed checkpoint: ") + e.what();
    return false;
  }
}

// ---------------------------------------------------------------------------
// Inference helpers
// ---------------------------------------------------------------------------
std::vector<float> scoreMoves(const StyleModel& model, const std::string& fen, const std::vector<std::string>& legalMoves,
                              int playerColor) {
  if (!model.wellFormed() || legalMoves.empty()) return {};
  auto feats = buildAllFeatures(fen, legalMoves, playerColor);
  std::vector<float> scores;
  scores.reserve(feats.size());
  for (const Features& f : feats) scores.push_back(model.score(f));
  return scores;
}

int chooseMoveIndex(const std::vector<float>& scores, double temperature, std::mt19937_64& rng) {
  if (scores.empty()) return -1;
  if (temperature <= 0.02) {
    float mx = *std::max_element(scores.begin(), scores.end());
    std::vector<int> ties;
    for (int i = 0; i < static_cast<int>(scores.size()); ++i) {
      if (scores[i] >= mx - 1e-9f) ties.push_back(i);
    }
    std::uniform_int_distribution<int> pick(0, static_cast<int>(ties.size()) - 1);
    return ties[pick(rng)];
  }
  double mx = *std::max_element(scores.begin(), scores.end());
  std::vector<double> weights(scores.size());
  for (size_t i = 0; i < scores.size(); ++i) weights[i] = std::exp((static_cast<double>(scores[i]) - mx) / temperature);
  std::discrete_distribution<int> dist(weights.begin(), weights.end());
  return dist(rng);
}

}  // namespace style
