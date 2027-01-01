// C++ unit tests for OpenKnight: Stockfish-delegated rules/notation, move
// features, .oknm/.okck serialization, supervised training + checkpoint resume,
// analysis classification, dataset parsing and local storage.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "app/analysis.hpp"
#include "app/store.hpp"
#include "data/dataset.hpp"
#include "engine/engine_service.hpp"
#include "engine/rules.hpp"
#include "style/features.hpp"
#include "style/model.hpp"
#include "test_util.hpp"
#include "util/util.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string sourceDir() {
#ifdef OPENKNIGHT_SOURCE_DIR
  return OPENKNIGHT_SOURCE_DIR;
#else
  return ".";
#endif
}

// Returns a process-wide EngineService when Stockfish can be found, else null.
// Engine-dependent tests print a skip note instead of failing when no engine
// is installed (the server itself also starts without Stockfish and reports it
// in /api/info).
engine::EngineService* testEngine() {
  static bool tried = false;
  static std::unique_ptr<engine::EngineService> service;
  if (!tried) {
    tried = true;
    auto svc = std::make_unique<engine::EngineService>();
    const char* env = std::getenv("OPENKNIGHT_ENGINE");
    std::string explicitPath = env ? env : "";
    std::string err;
    if (svc->init(explicitPath, sourceDir(), &err)) {
      service = std::move(svc);
    } else {
      std::cerr << "  [skip] Stockfish unavailable for engine-dependent test: " << err << "\n";
    }
  }
  return service.get();
}

#define REQUIRE_ENGINE()                       \
  engine::EngineService* eng = testEngine();   \
  if (!eng) return

std::string readTextFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Four legal start-position candidates used as fake examples (no engine
// needed: features are derived from FEN + the explicit legal move list).
std::vector<style::Example> syntheticExamples() {
  const std::string fen = engine::kStartFen;
  const std::vector<std::string> legal = {"a2a3", "b2b3", "c2c3", "d2d3", "e2e4", "f2f3", "g2g3", "h2h3",
                                         "a2a4", "b2b4", "c2c4", "d2d4", "f2f4", "g2g4", "h2h4", "b1a3",
                                         "b1c3", "g1f3", "g1h3", "a2a4"};
  std::vector<uint16_t> encoded;
  for (size_t i = 0; i + 1 < legal.size(); ++i) encoded.push_back(rules::encodeMove(legal[i]));
  // parent: pick targets among indices [0..18] (ignore duplicate last entry)
  std::vector<style::Example> out;
  int targets[] = {4, 11, 4, 17, 4, 4, 11, 17, 4, 11, 4, 17};
  for (int t : targets) {
    style::Example e;
    e.fen = fen;
    e.legalMoves = encoded;
    e.target = static_cast<uint16_t>(t);
    e.playerColor = 0;
    out.push_back(e);
  }
  return out;
}

style::StyleModel makeModel(int hidden, uint64_t seed = 123) {
  style::TrainConfig cfg;
  cfg.hidden = hidden;
  cfg.epochs = 1;
  cfg.batchSize = 4;
  cfg.valSplit = 0.0;
  cfg.seed = seed;
  auto ex = syntheticExamples();
  style::Trainer trainer(cfg, ex, nullptr);
  style::StyleModel model;
  style::AdamState adam;
  if (trainer.valid()) trainer.initFresh(model, adam);
  return model;
}

double cpForWinPercent(double target) {
  // Inverse of analysis::winPercent(scoreCp, 0).
  const double k = 0.00368208;
  return -std::log(100.0 / target - 1.0) / k;
}

}  // namespace

// ===========================================================================
// Rules / notation / Stockfish-delegated legality
// ===========================================================================
TEST(rules_start_position_has_20_legal_moves) {
  REQUIRE_ENGINE();
  engine::PositionInfo info;
  std::string err;
  CHECK(eng->inspect(engine::kStartFen, {}, info, &err));
  CHECK_EQ(info.legalMoves.size(), size_t(20));
  CHECK(!info.inCheck);
  CHECK_EQ(info.fen, std::string(engine::kStartFen));
  CHECK(std::find(info.legalMoves.begin(), info.legalMoves.end(), "e2e4") != info.legalMoves.end());
  CHECK(std::find(info.legalMoves.begin(), info.legalMoves.end(), "g1f3") != info.legalMoves.end());
  CHECK(std::find(info.legalMoves.begin(), info.legalMoves.end(), "e2e5") == info.legalMoves.end());

  // Position progression and check detection come from Stockfish too.
  engine::PositionInfo after;
  CHECK(eng->inspect(engine::kStartFen, {"e2e4", "e7e5", "d1h5", "b8c6", "f1c4", "g8f6", "h5f7"}, after, &err));
  // Scholar's mate: the black king is in check, cannot capture f7 (the bishop
  // on c4 defends it) and has no other legal move.
  CHECK(after.inCheck);
  CHECK(after.legalMoves.empty());

  // A plain check (not mate) still leaves legal replies.
  // 1.e4 e5 2.Bc4 Nc6 3.Qh5 g6 4.Qxe5+ and 4...Qe7 blocks the check.
  engine::PositionInfo notMate;
  CHECK(eng->inspect(engine::kStartFen, {"e2e4", "e7e5", "f1c4", "b8c6", "d1h5", "g7g6", "h5e5"}, notMate, &err));
  CHECK(notMate.inCheck);
  CHECK(!notMate.legalMoves.empty());
  CHECK(std::find(notMate.legalMoves.begin(), notMate.legalMoves.end(), "d8e7") != notMate.legalMoves.end());
}

TEST(rules_kiwipete_legality_and_san) {
  REQUIRE_ENGINE();
  const std::string kiwipete = "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1";
  engine::PositionInfo info;
  std::string err;
  CHECK(eng->inspect(kiwipete, {}, info, &err));
  CHECK_EQ(info.legalMoves.size(), size_t(48));
  CHECK(!info.inCheck);

  auto san = [&](const std::string& uci) {
    engine::PositionInfo next;
    std::string e;
    if (!eng->inspect(kiwipete, {uci}, next, &e)) return std::string("<fail>");
    return rules::sanFor(info, uci, next);
  };
  CHECK_EQ(san("e1g1"), std::string("O-O"));
  CHECK_EQ(san("e1c1"), std::string("O-O-O"));
  CHECK_EQ(san("e5f7"), std::string("Nxf7"));
  CHECK_EQ(san("a2a3"), std::string("a3"));

  auto uci = [&](const std::string& s) {
    auto m = rules::uciFromSan(info, s);
    return m ? *m : std::string("<none>");
  };
  CHECK_EQ(uci("O-O"), std::string("e1g1"));
  CHECK_EQ(uci("O-O-O"), std::string("e1c1"));
  CHECK_EQ(uci("Nxf7"), std::string("e5f7"));
  CHECK_EQ(uci("Nxf7+"), std::string("e5f7"));
}

TEST(rules_start_position_san_resolution) {
  REQUIRE_ENGINE();
  engine::PositionInfo start;
  std::string err;
  CHECK(eng->inspect(engine::kStartFen, {}, start, &err));
  auto uci = [&](const std::string& s) {
    auto m = rules::uciFromSan(start, s);
    return m ? *m : std::string("<none>");
  };
  CHECK_EQ(uci("e4"), std::string("e2e4"));
  CHECK_EQ(uci("Nf3"), std::string("g1f3"));
  CHECK_EQ(uci("Nc3"), std::string("b1c3"));
  CHECK_EQ(uci("a3"), std::string("a2a3"));
  CHECK_EQ(uci("Ke2"), std::string("<none>"));  // illegal SAN must not resolve
  CHECK_EQ(uci("O-O"), std::string("<none>"));  // castling unavailable at start

  engine::PositionInfo next;
  CHECK(eng->inspect(engine::kStartFen, {"e2e4"}, next, &err));
  CHECK_EQ(rules::sanFor(start, "e2e4", next), std::string("e4"));
  // En passant SAN: after 1.e4 a6 2.e5 d5, exd6 e.p. is legal.
  engine::PositionInfo ep;
  CHECK(eng->inspect(engine::kStartFen, {"e2e4", "a7a6", "e4e5", "d7d5"}, ep, &err));
  engine::PositionInfo epAfter;
  CHECK(eng->inspect(ep.fen, {"e5d6"}, epAfter, &err));
  CHECK_EQ(rules::sanFor(ep, "e5d6", epAfter), std::string("exd6"));
  CHECK(rules::isCaptureMove(rules::parseBoard(ep.fen), "e5d6"));
}

TEST(rules_san_promotion_and_tokenizer) {
  REQUIRE_ENGINE();
  // White pawn on a7 can promote by capturing a knight on b8.
  const std::string fen = "1n2k3/P7/8/8/8/8/8/4K3 w - - 0 1";
  engine::PositionInfo info;
  std::string err;
  CHECK(eng->inspect(fen, {}, info, &err));
  engine::PositionInfo next;
  CHECK(eng->inspect(fen, {"a7b8q"}, next, &err));
  CHECK_EQ(rules::sanFor(info, "a7b8q", next), std::string("axb8=Q+"));
  auto m = rules::uciFromSan(info, "axb8=Q+");
  CHECK(m.has_value());
  if (m) CHECK_EQ(*m, std::string("a7b8q"));
  CHECK(rules::uciFromSan(info, "axb8=R").has_value());  // under-promotion to rook is legal here
  CHECK(!rules::uciFromSan(info, "axb8=K").has_value());  // a king is never a promotion target

  auto tokens = rules::tokenizePgnMoves("1. e4 e5 2. Nf3 {comment} Nc6! $1 3. Bb5 a6 (3... Nf6) 4. Ba4 1-0");
  const std::vector<std::string> expected = {"e4", "e5", "Nf3", "Nc6", "Bb5", "a6", "Ba4"};
  CHECK_EQ(tokens.size(), expected.size());
  for (size_t i = 0; i < expected.size() && i < tokens.size(); ++i) CHECK_EQ(tokens[i], expected[i]);

  // Chess.com returns full PGN with tag pairs and clock comments; headers must
  // not become SAN tokens.
  const std::string fullPgn =
      "[Event \"Live Chess\"]\n"
      "[Site \"Chess.com\"]\n"
      "[Date \"2026.12.01\"]\n"
      "[White \"Alice\"]\n"
      "[Black \"Bob\"]\n"
      "[Result \"1-0\"]\n"
      "[ECOUrl \"Opening [sic] line\"]\n"
      "\n"
      "1. e4 {[%clk 0:04:59.9]} 1... e5 {[%clk 0:04:58.1]} 2. Nf3 Nc6 1-0\n";
  auto fullTokens = rules::tokenizePgnMoves(fullPgn);
  const std::vector<std::string> fullExpected = {"e4", "e5", "Nf3", "Nc6"};
  CHECK_EQ(fullTokens.size(), fullExpected.size());
  for (size_t i = 0; i < fullExpected.size() && i < fullTokens.size(); ++i) {
    CHECK_EQ(fullTokens[i], fullExpected[i]);
  }
}

TEST(rules_checkmate_stalemate_and_helpers) {
  REQUIRE_ENGINE();
  const std::string mate = "7k/6Q1/6K1/8/8/8/8/8 b - - 0 1";
  const std::string stale = "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1";
  engine::PositionInfo m, s;
  std::string err;
  CHECK(eng->inspect(mate, {}, m, &err));
  CHECK(eng->inspect(stale, {}, s, &err));
  CHECK(m.legalMoves.empty());
  CHECK(m.inCheck);      // checkmate
  CHECK(s.legalMoves.empty());
  CHECK(!s.inCheck);     // stalemate

  CHECK(rules::insufficientMaterial(rules::parseBoard("8/8/8/8/8/8/4k3/4K3 w - - 0 1")));
  CHECK(rules::insufficientMaterial(rules::parseBoard("8/8/8/8/8/8/4k3/4KB2 w - - 0 1")));
  CHECK(!rules::insufficientMaterial(rules::parseBoard(engine::kStartFen)));

  CHECK_EQ(rules::squareFromName("e4"), 28);
  CHECK_EQ(rules::squareName(28), std::string("e4"));
  CHECK_EQ(rules::squareFromName("z9"), -1);
  // Encoding: bits 0-5 from, bits 6-11 to, bits 12-14 promotion piece (n=1,b=2,r=3,q=4).
  CHECK_EQ(rules::encodeMove("e2e4"), uint16_t(12 | (28 << 6)));
  CHECK_EQ(rules::encodeMove("a7a8q"), uint16_t(48 | (56 << 6) | (4 << 12)));
  CHECK_EQ(rules::decodeMove(rules::encodeMove("e2e4")), std::string("e2e4"));
  CHECK_EQ(rules::decodeMove(rules::encodeMove("a7a8q")), std::string("a7a8q"));
  CHECK_EQ(rules::decodeMove(rules::encodeMove("b7b8n")), std::string("b7b8n"));
  CHECK_EQ(rules::normalizeFenKey(engine::kStartFen), std::string("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq -"));
  rules::Board b = rules::parseBoard(engine::kStartFen);
  CHECK(!rules::isCaptureMove(b, "e2e4"));
  CHECK(rules::isCaptureMove(rules::parseBoard("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1"), "e5d6"));
}

// ===========================================================================
// Features + style model
// ===========================================================================
TEST(features_are_sparse_and_distinguish_moves) {
  REQUIRE_ENGINE();
  engine::PositionInfo info;
  std::string err;
  CHECK(eng->inspect(engine::kStartFen, {}, info, &err));
  auto all = style::buildAllFeatures(engine::kStartFen, info.legalMoves, 0);
  CHECK_EQ(all.size(), info.legalMoves.size());
  auto idxOf = [&](const std::string& uci) {
    auto it = std::find(info.legalMoves.begin(), info.legalMoves.end(), uci);
    return it == info.legalMoves.end() ? size_t(999) : static_cast<size_t>(it - info.legalMoves.begin());
  };
  const auto& e4 = all[idxOf("e2e4")];
  const auto& d4 = all[idxOf("d2d4")];
  const auto& nf3 = all[idxOf("g1f3")];
  for (const auto* f : {&e4, &d4, &nf3}) {
    CHECK(f->count > 0);
    CHECK(f->count <= style::kMaxNonZero);
    for (int i = 0; i < f->count; ++i) {
      CHECK(f->idx[i] >= 0);
      CHECK(f->idx[i] < style::kFeatureDim);
    }
  }
  // Different from-squares must yield different feature sets.
  bool sameFeatures = e4.count == d4.count;
  for (int i = 0; i < e4.count && sameFeatures; ++i) sameFeatures = e4.idx[i] == d4.idx[i];
  CHECK(!sameFeatures);
  CHECK(style::buildFeatures(engine::kStartFen, info.legalMoves, static_cast<int>(idxOf("e2e4")), 0).count == e4.count);
  for (int i = 0; i < style::kFeatureDim; ++i) {
    const char* name = style::featureGroupName(i);
    CHECK(name != nullptr && std::string(name) != "unknown");
  }
  CHECK_EQ(std::string(style::featureGroupName(0)), std::string("moving_piece"));
  CHECK_EQ(std::string(style::featureGroupName(193)), std::string("material_phase"));
}

TEST(model_save_load_and_rejection_of_corruption) {
  style::StyleModel model = makeModel(12);
  CHECK(model.wellFormed());
  CHECK_EQ(model.hidden, 12);
  CHECK_EQ(model.inputDim, style::kFeatureDim);
  CHECK_EQ(model.W1.size(), size_t(12 * style::kFeatureDim));
  CHECK_EQ(model.paramCount(), size_t(12 * style::kFeatureDim + 2 * 12 + 1));
  model.meta.name = "Unit test model";
  model.meta.player = "Tester";
  model.meta.createdAt = "2026-01-01T00:00:00Z";
  model.meta.hidden = 12;
  model.meta.trainingExamples = 42;

  std::string err;
  std::vector<uint8_t> bytes = style::serializeModel(model, &err);
  CHECK(err.empty());
  CHECK(bytes.size() > 32);
  CHECK_EQ(std::string(reinterpret_cast<const char*>(bytes.data()), 4), std::string("OKNM"));

  style::StyleModel loaded;
  CHECK(style::deserializeModel(bytes.data(), bytes.size(), loaded, &err));
  CHECK(loaded.wellFormed());
  CHECK_EQ(loaded.hidden, 12);
  CHECK_EQ(loaded.meta.name, std::string("Unit test model"));
  CHECK_EQ(loaded.meta.player, std::string("Tester"));
  CHECK_EQ(loaded.W1.size(), model.W1.size());
  CHECK_EQ(loaded.w2.size(), model.w2.size());
  CHECK_NEAR(loaded.b2, model.b2, 1e-9);
  for (size_t i = 0; i < loaded.W1.size(); i += 37) CHECK_NEAR(loaded.W1[i], model.W1[i], 1e-9);

  // Wrong magic.
  {
    auto bad = bytes;
    bad[0] = 'X';
    style::StyleModel out;
    CHECK(!style::deserializeModel(bad.data(), bad.size(), out, &err));
    CHECK(err.find("signature") != std::string::npos || err.find("wrong file type") != std::string::npos);
  }
  // Truncated file.
  {
    style::StyleModel out;
    CHECK(!style::deserializeModel(bytes.data(), bytes.size() - 10, out, &err));
  }
  // Corrupted weight (checksum).
  {
    auto bad = bytes;
    bad[bad.size() / 2] ^= 0x40;
    style::StyleModel out;
    CHECK(!style::deserializeModel(bad.data(), bad.size(), out, &err));
    CHECK(err.find("checksum") != std::string::npos || err.find("Checksum") != std::string::npos);
  }
  // Oversized payload rejected before allocating.
  {
    style::StyleModel out;
    std::vector<uint8_t> huge(style::kMaxModelBytes + 1, 0);
    CHECK(!style::deserializeModel(huge.data(), huge.size(), out, &err));
    CHECK(err.find("limit") != std::string::npos);
  }
  // Malformed model cannot be serialized.
  {
    style::StyleModel invalid;
    invalid.hidden = 5;
    auto b = style::serializeModel(invalid, &err);
    CHECK(b.empty());
    CHECK(!err.empty());
  }
}

TEST(model_inference_and_sampling) {
  REQUIRE_ENGINE();
  engine::PositionInfo info;
  std::string err;
  CHECK(eng->inspect(engine::kStartFen, {}, info, &err));
  style::StyleModel model = makeModel(8);
  auto scores = style::scoreMoves(model, engine::kStartFen, info.legalMoves, 0);
  CHECK_EQ(scores.size(), info.legalMoves.size());
  for (float s : scores) CHECK(std::isfinite(s));
  // A model with W1 and w2 zero scores everything 0 -> uniform sampling.
  std::mt19937_64 rng(7);
  for (int i = 0; i < 50; ++i) {
    int idx = style::chooseMoveIndex(scores, 1.0, rng);
    CHECK(idx >= 0);
    CHECK(idx < static_cast<int>(scores.size()));
  }
  auto maxIt = std::max_element(scores.begin(), scores.end());
  int argmax = static_cast<int>(maxIt - scores.begin());
  CHECK_EQ(style::chooseMoveIndex(scores, 0.0, rng), argmax);
  // Empty candidate lists and malformed models yield no scores (callers then
  // fall back to a legal move supplied by Stockfish).
  CHECK(style::scoreMoves(model, engine::kStartFen, {}, 0).empty());
  style::StyleModel broken;
  CHECK(style::scoreMoves(broken, engine::kStartFen, info.legalMoves, 0).empty());
}

TEST(training_learns_synthetic_preference) {
  style::TrainConfig cfg;
  cfg.epochs = 120;
  cfg.hidden = 16;
  cfg.learningRate = 0.05;
  cfg.batchSize = 4;
  cfg.l2 = 0.0;
  cfg.valSplit = 0.0;
  cfg.seed = 7;
  CHECK_EQ(style::validateTrainConfig(cfg), std::string(""));

  auto examples = syntheticExamples();
  std::string err;
  style::Trainer trainer(cfg, examples, &err);
  CHECK(trainer.valid());
  CHECK_EQ(trainer.totalExamples(), 12);
  CHECK_EQ(trainer.trainCount(), 12);
  // With valSplit 0 there is no held-out set; validation mirrors the train set.
  CHECK_EQ(trainer.valCount(), 12);

  style::StyleModel model;
  style::AdamState adam;
  trainer.initFresh(model, adam);
  CHECK(model.wellFormed());
  CHECK_EQ(model.hidden, 16);
  CHECK(adam.compatible(model));

  double firstLoss = 0.0, lastLoss = 0.0;
  for (int epoch = 1; epoch <= cfg.epochs; ++epoch) {
    style::EpochMetrics m = trainer.trainEpoch(model, adam, epoch, [] { return false; }, [](int) {});
    CHECK(m.ok);
    CHECK(!m.cancelled);
    if (epoch == 1) firstLoss = m.trainLoss;
    lastLoss = m.trainLoss;
  }
  CHECK(lastLoss < firstLoss);
  CHECK(adam.step > 0);

  // The learned preference is e2e4 (target index 4 in the synthetic examples).
  auto legal = syntheticExamples()[0].legalMoves;
  std::vector<std::string> moves;
  for (uint16_t c : legal) moves.push_back(rules::decodeMove(c));
  auto scores = style::scoreMoves(model, engine::kStartFen, moves, 0);
  auto argmax = std::max_element(scores.begin(), scores.end());
  CHECK_EQ(static_cast<int>(argmax - scores.begin()), 4);
  // All three preferred moves (e2e4, d2d4, g1f3) outscore every alternative.
  std::vector<int> ranked(scores.size());
  for (size_t i = 0; i < ranked.size(); ++i) ranked[i] = static_cast<int>(i);
  std::sort(ranked.begin(), ranked.end(), [&](int a, int b) { return scores[a] > scores[b]; });
  std::vector<int> top3 = {ranked[0], ranked[1], ranked[2]};
  std::sort(top3.begin(), top3.end());
  const std::vector<int> expectedTop3 = {4, 11, 17};
  CHECK(top3 == expectedTop3);
}

TEST(training_rejects_too_few_examples_and_bad_config) {
  std::vector<style::Example> few = syntheticExamples();
  few.resize(3);
  style::TrainConfig cfg;
  std::string err;
  style::Trainer bad(cfg, few, &err);
  CHECK(!bad.valid());
  CHECK(!err.empty());

  style::TrainConfig c;
  c.epochs = 0;
  CHECK(!style::validateTrainConfig(c).empty());
  c = style::TrainConfig();
  c.hidden = 4;
  CHECK(!style::validateTrainConfig(c).empty());
  c = style::TrainConfig();
  c.hidden = 256;
  CHECK(!style::validateTrainConfig(c).empty());
  c = style::TrainConfig();
  c.valSplit = 0.9;
  CHECK(!style::validateTrainConfig(c).empty());
  c = style::TrainConfig();
  c.batchSize = 1;
  CHECK(!style::validateTrainConfig(c).empty());
  c = style::TrainConfig();
  c.learningRate = 0;
  CHECK(!style::validateTrainConfig(c).empty());
}

TEST(training_cancellation_stops_epoch) {
  style::TrainConfig cfg;
  cfg.epochs = 2;
  cfg.hidden = 8;
  cfg.batchSize = 4;
  auto examples = syntheticExamples();
  std::string err;
  style::Trainer trainer(cfg, examples, &err);
  CHECK(trainer.valid());
  style::StyleModel model;
  style::AdamState adam;
  trainer.initFresh(model, adam);
  auto m = trainer.trainEpoch(model, adam, 1, [] { return true; }, [](int) {});
  CHECK(m.cancelled);
  CHECK(!m.ok);
}

TEST(checkpoint_roundtrip_and_trainer_resume_equivalence) {
  style::TrainConfig cfg;
  cfg.epochs = 6;
  cfg.hidden = 8;
  cfg.learningRate = 0.006;
  cfg.batchSize = 4;
  cfg.l2 = 0.0005;
  cfg.valSplit = 0.25;
  cfg.seed = 99;
  cfg.checkpointEveryEpochs = 2;
  auto examples = syntheticExamples();
  std::string err;

  // Reference run: six uninterrupted epochs.
  style::Trainer trainer(cfg, examples, &err);
  CHECK(trainer.valid());
  style::StyleModel refModel;
  style::AdamState refAdam;
  trainer.initFresh(refModel, refAdam);
  style::EpochMetrics refLast;
  for (int epoch = 1; epoch <= 6; ++epoch) {
    refLast = trainer.trainEpoch(refModel, refAdam, epoch, [] { return false; }, [](int) {});
    CHECK(refLast.ok);
  }

  // Interrupted run: three epochs, serialize, deserialize, three more epochs.
  style::Trainer trainerA(cfg, examples, &err);
  style::StyleModel modelA;
  style::AdamState adamA;
  trainerA.initFresh(modelA, adamA);
  for (int epoch = 1; epoch <= 3; ++epoch) {
    auto m = trainerA.trainEpoch(modelA, adamA, epoch, [] { return false; }, [](int) {});
    CHECK(m.ok);
  }
  style::Checkpoint ck;
  ck.name = "unit-test checkpoint";
  ck.createdAt = util::nowIso8601();
  ck.config = cfg;
  ck.state.epochsDone = 3;
  ck.state.globalStep = adamA.step;
  ck.model = modelA;
  ck.adam = adamA;
  ck.examples = examples;
  ck.player = "Tester";
  ck.datasetName = "synthetic";
  ck.datasetGames = 2;

  std::vector<uint8_t> bytes = style::serializeCheckpoint(ck, &err);
  CHECK(err.empty());
  CHECK(bytes.size() > 64);
  CHECK_EQ(std::string(reinterpret_cast<const char*>(bytes.data()), 4), std::string("OKCK"));

  std::string header;
  CHECK(style::readCheckpointHeaderJson(bytes.data(), bytes.size(), header, &err));
  json hj = json::parse(header);
  CHECK_EQ(hj.value("kind", std::string("")), std::string("openknight-checkpoint"));
  CHECK_EQ(hj.value("formatVersion", 0), 1);

  style::Checkpoint loaded;
  CHECK(style::deserializeCheckpoint(bytes.data(), bytes.size(), loaded, &err));
  CHECK_EQ(loaded.examples.size(), examples.size());
  CHECK_EQ(loaded.state.epochsDone, 3);
  CHECK_EQ(loaded.config.epochs, 6);
  CHECK_EQ(loaded.player, std::string("Tester"));
  CHECK_EQ(loaded.model.hidden, 8);
  CHECK_EQ(loaded.adam.step, adamA.step);
  CHECK(loaded.adam.compatible(loaded.model));

  // Corrupt checkpoint must fail the checksum.
  {
    auto bad = bytes;
    bad[bad.size() - 3] ^= 0x55;
    style::Checkpoint out;
    CHECK(!style::deserializeCheckpoint(bad.data(), bad.size(), out, &err));
  }

  // Resume from the deserialized checkpoint with a freshly constructed Trainer.
  cfg.epochs = 10;
  style::Trainer trainerB(cfg, loaded.examples, &err);
  CHECK(trainerB.valid());
  style::StyleModel modelB = loaded.model;
  style::AdamState adamB = loaded.adam;
  style::EpochMetrics resumedLast;
  for (int epoch = 4; epoch <= 6; ++epoch) {
    resumedLast = trainerB.trainEpoch(modelB, adamB, epoch, [] { return false; }, [](int) {});
    CHECK(resumedLast.ok);
  }
  CHECK_NEAR(resumedLast.trainLoss, refLast.trainLoss, 1e-9);
  CHECK_NEAR(resumedLast.valLoss, refLast.valLoss, 1e-9);
  CHECK_NEAR(resumedLast.valAccuracy, refLast.valAccuracy, 1e-12);
  CHECK_EQ(adamB.step, refAdam.step);
  CHECK_EQ(modelB.W1.size(), refModel.W1.size());
  for (size_t i = 0; i < modelB.W1.size(); i += 17) CHECK_NEAR(modelB.W1[i], refModel.W1[i], 1e-5);
  CHECK_NEAR(modelB.b2, refModel.b2, 1e-5);
}

// ===========================================================================
// Analysis classification
// ===========================================================================
TEST(analysis_win_percent_and_thresholds) {
  CHECK_NEAR(analysis::winPercent(0, 0), 50.0, 1e-9);
  CHECK(analysis::winPercent(100, 0) > 50.0);
  CHECK(analysis::winPercent(-100, 0) < 50.0);
  CHECK_NEAR(analysis::winPercent(0, 0), 100.0 - analysis::winPercent(0, 0), 1e-9);
  CHECK_NEAR(analysis::winPercent(0, 3), 100.0, 1e-9);
  CHECK_NEAR(analysis::winPercent(0, -2), 0.0, 1e-9);

  analysis::Thresholds t;
  CHECK_EQ(analysis::validateThresholds(t), std::string(""));
  analysis::Thresholds bad = t;
  bad.good = 1.0;  // less than great
  CHECK(!analysis::validateThresholds(bad).empty());
  bad = t;
  bad.best = -1.0;
  CHECK(!analysis::validateThresholds(bad).empty());
  bad = t;
  bad.brilliant = 5.0;  // greater than great
  CHECK(!analysis::validateThresholds(bad).empty());
}

TEST(analysis_classify_threshold_bands) {
  analysis::Thresholds th;
  const std::string fen = engine::kStartFen;
  auto before = [&]() {
    engine::Analysis a;
    a.valid = true;
    a.bestMove = "e7e5";
    a.scoreCp = 0;
    a.depth = 12;
    return a;
  };
  auto afterWithLoss = [&](double winPctForOpponent) {
    engine::Analysis a;
    a.valid = true;
    a.bestMove = "g1f3";
    a.scoreCp = static_cast<int>(std::lround(cpForWinPercent(winPctForOpponent)));
    a.depth = 12;
    return a;
  };
  // before: 50% for mover. after: opponent's win% = win; mover's after = 100 - win; loss = win - 50.
  auto c = analysis::classify("e2e4", before(), afterWithLoss(51.0), false, fen, th);
  CHECK(c.classified);
  CHECK_EQ(c.label, std::string("Great"));  // loss 1.0 in [0.5, 2)

  c = analysis::classify("e2e4", before(), afterWithLoss(53.0), false, fen, th);
  CHECK_EQ(c.label, std::string("Good"));  // loss 3.0 in [2, 5)

  c = analysis::classify("e2e4", before(), afterWithLoss(57.0), false, fen, th);
  CHECK_EQ(c.label, std::string("Inaccuracy"));  // loss 7.0 in [5, 10)

  c = analysis::classify("e2e4", before(), afterWithLoss(65.0), false, fen, th);
  CHECK_EQ(c.label, std::string("Mistake"));  // loss 15 in [10, 20)

  c = analysis::classify("e2e4", before(), afterWithLoss(80.0), false, fen, th);
  CHECK_EQ(c.label, std::string("Blunder"));  // loss 30 >= 20

  // Engine top move is always Best (or Book when in book), even after a quiet loss.
  c = analysis::classify("e7e5", before(), afterWithLoss(53.0), false, fen, th);
  CHECK_EQ(c.label, std::string("Best"));
  c = analysis::classify("e2e4", before(), afterWithLoss(80.0), true, fen, th);
  CHECK_EQ(c.label, std::string("Book"));
  CHECK(c.book);

  // Missing/unusable analysis stays unclassified.
  engine::Analysis broken;
  c = analysis::classify("e2e4", broken, afterWithLoss(51.0), false, fen, th);
  CHECK(!c.classified);
  CHECK_EQ(c.label, std::string("Unclassified"));

  // Book detection on the embedded lines.
  CHECK(analysis::isBookMove({}, "e2e4"));
  CHECK(!analysis::isBookMove({}, "a2a3"));
  CHECK(analysis::isBookMove({"e2e4", "e7e5"}, "g1f3"));
  CHECK(!analysis::isBookMove({"e2e4", "c7c5"}, "g1f3") == false);  // e4 c5 Nf3 is in the book
  CHECK(analysis::isBookMove({"e2e4", "c7c5"}, "g1f3"));
}

TEST(analysis_sacrifice_heuristic) {
  // White queen captures a rook on e2 that is defended by the black pawn on d3.
  const std::string fen = "4k3/8/8/8/8/3p4/2Q1r3/4K3 w - - 0 1";
  CHECK(analysis::isSacrifice(fen, "c2e2"));
  // Capturing an undefended rook with the queen is not flagged as a sacrifice.
  CHECK(!analysis::isSacrifice("4k3/8/8/8/8/8/2Q1r3/4K3 w - - 0 1", "c2e2"));
  // Queen takes a pawn defended by a knight (a cheaper attacker than the queen).
  CHECK(analysis::isSacrifice("4k3/4p3/8/5n2/8/8/4Q3/4K3 w - - 0 1", "e2e7"));
  // A pawn defended only by the king is not flagged: the heuristic only counts
  // strictly cheaper attackers (not the king), so this is documented as a
  // limitation of the sacrifice signal.
  CHECK(!analysis::isSacrifice("4k3/4p3/8/8/8/8/4Q3/4K3 w - - 0 1", "e2e7"));
  // Pawn takes a defended pawn: equal value, not a sacrifice.
  CHECK(!analysis::isSacrifice("4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1", "e4d5"));
}

// ===========================================================================
// Datasets
// ===========================================================================
static json minimalDatasetJson() {
  json g{{"uuid", "u1"},
         {"url", "https://example.invalid/game/1"},
         {"white", "Alice"},
         {"black", "Bob"},
         {"playerColor", "white"},
         {"playerResult", "win"},
         {"result", "1-0"},
         {"timeClass", "blitz"},
         {"timeControl", "300"},
         {"rated", true},
         {"eco", "C20"},
         {"rules", "chess"},
         {"endTime", 1735689600},
         {"endedAt", "2025-01-01"},
         {"playerRating", 1500},
         {"opponentRating", 1480},
         {"opponent", "Bob"},
         {"pgn", "e4 e5 Nf3 Nc6 Bb5 a6"}};
  return json{{"format", "openknight-dataset"},
              {"formatVersion", 1},
              {"name", "Unit test dataset"},
              {"player", "Alice"},
              {"source", "import"},
              {"exportedAt", "2025-01-02T00:00:00Z"},
              {"dateRange", {{"from", "2025-01-01"}, {"to", "2025-01-01"}}},
              {"filters", {{"color", "any"}, {"timeClass", "all"}, {"rated", "all"}, {"result", "all"}, {"maxGames", 300}}},
              {"stats", {{"games", 1}, {"skipped", 0}, {"skipReasons", json::object()}}},
              {"games", json::array({g})}};
}

TEST(dataset_parse_export_roundtrip) {
  json j = minimalDatasetJson();
  data::Dataset ds;
  std::string err;
  std::vector<std::string> warnings;
  CHECK(data::datasetFromJson(j, ds, &err, &warnings));
  CHECK_EQ(ds.name, std::string("Unit test dataset"));
  CHECK_EQ(ds.player, std::string("Alice"));
  CHECK_EQ(ds.games.size(), size_t(1));
  CHECK_EQ(ds.games[0].pgn, std::string("e4 e5 Nf3 Nc6 Bb5 a6"));
  CHECK_EQ(ds.games[0].playerResult, std::string("win"));
  CHECK_EQ(ds.games[0].opponent, std::string("Bob"));
  CHECK(ds.games[0].rated);
  CHECK_EQ(warnings.size(), size_t(0));

  json out = data::datasetToJson(ds);
  CHECK_EQ(out.value("format", std::string("")), std::string("openknight-dataset"));
  CHECK_EQ(out.value("formatVersion", 0), 1);
  data::Dataset ds2;
  CHECK(data::datasetFromJson(out, ds2, &err));
  CHECK_EQ(ds2.games.size(), size_t(1));
  CHECK_EQ(ds2.games[0].uuid, std::string("u1"));
  CHECK_EQ(ds2.player, ds.player);
}

TEST(dataset_rejects_invalid_inputs) {
  data::Dataset ds;
  std::string err;
  json j = minimalDatasetJson();
  CHECK(!data::datasetFromJson(json::array(), ds, &err));

  auto bad = minimalDatasetJson();
  bad["format"] = "something-else";
  CHECK(!data::datasetFromJson(bad, ds, &err));
  CHECK(err.find("format") != std::string::npos);

  bad = minimalDatasetJson();
  bad["formatVersion"] = 2;
  CHECK(!data::datasetFromJson(bad, ds, &err));

  bad = minimalDatasetJson();
  bad["games"][0]["playerColor"] = "purple";
  CHECK(!data::datasetFromJson(bad, ds, &err));
  CHECK(err.find("playerColor") != std::string::npos);

  bad = minimalDatasetJson();
  bad["games"][0]["result"] = "2-0";
  CHECK(!data::datasetFromJson(bad, ds, &err));

  bad = minimalDatasetJson();
  bad["games"][0]["endedAt"] = "01/02/2025";
  CHECK(!data::datasetFromJson(bad, ds, &err));

  bad = minimalDatasetJson();
  bad["games"][0].erase("pgn");
  CHECK(!data::datasetFromJson(bad, ds, &err));

  // Limit on number of games.
  json two = minimalDatasetJson();
  two["games"].push_back(two["games"][0]);
  two["games"][1]["uuid"] = "u2";
  CHECK(!data::datasetFromJson(two, ds, &err, nullptr, 1));
  CHECK(err.find("too many") != std::string::npos || err.find("limit") != std::string::npos);
}

TEST(dataset_filters_validation) {
  data::Filters f;
  CHECK_EQ(data::validateFilters(f), std::string(""));
  CHECK_EQ(data::lowercase("Alice_1"), std::string("alice_1"));
  CHECK(data::validUsername("hikaru"));
  CHECK(data::validUsername("a-b_c"));
  CHECK(!data::validUsername("bad name"));
  CHECK(!data::validUsername(""));
  CHECK(!data::validUsername("waytoolongusernamewaytoolongusernamewaytoolongusernamewaytoolongusernamewaytoolongusername"));
  CHECK(data::validIsoDate("2025-02-28"));
  CHECK(!data::validIsoDate("2025-13-01"));
  CHECK(!data::validIsoDate("2025-2-1"));

  data::Filters bad = f;
  bad.color = "green";
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.timeClass = "classical";
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.rated = "maybe";
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.result = "winning";
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.maxGames = 0;
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.maxGames = 2001;
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.dateFrom = "2025-02-01";
  bad.dateTo = "2025-01-01";
  CHECK(!data::validateFilters(bad).empty());
  bad = f;
  bad.opponent = std::string(60, 'x');
  CHECK(!data::validateFilters(bad).empty());

  json fj = {{"color", "white"}, {"timeClass", "blitz"}, {"rated", "rated"}, {"result", "win"},
             {"opponent", "bob"}, {"maxGames", 12}, {"dateFrom", "2025-01-01"}, {"dateTo", ""}};
  data::Filters parsed = data::filtersFromJson(fj);
  CHECK_EQ(parsed.color, std::string("white"));
  CHECK_EQ(parsed.timeClass, std::string("blitz"));
  CHECK_EQ(parsed.rated, std::string("rated"));
  CHECK_EQ(parsed.result, std::string("win"));
  CHECK_EQ(parsed.opponent, std::string("bob"));
  CHECK_EQ(parsed.maxGames, 12);
  CHECK_EQ(parsed.dateFrom, std::string("2025-01-01"));
  json back = data::filtersToJson(parsed);
  CHECK_EQ(back.value("color", std::string("")), std::string("white"));
  CHECK_EQ(back.value("maxGames", 0), 12);
}

TEST(dataset_sample_file_and_pgn_validation) {
  REQUIRE_ENGINE();
  std::ifstream f(fs::path(sourceDir()) / "samples" / "sample_dataset.json");
  CHECK(f.good());
  json j = json::parse(f);
  data::Dataset ds;
  std::string err;
  CHECK(data::datasetFromJson(j, ds, &err));
  CHECK_EQ(ds.player, std::string("SamplePlayer"));
  CHECK(ds.games.size() >= 12);
  CHECK(ds.games.size() <= 200);

  CHECK(data::validatePgnMoves("e4 e5 Nf3 Nc6 Bb5 a6", *eng, &err));
  CHECK(data::validatePgnMoves("1. e4 e5 2. Ke3", *eng, &err) == false);  // illegal move
  CHECK(!err.empty());
  CHECK(data::validatePgnMoves("e4 e5 Nf3 Nc6 Bb5 a6", *eng, &err));
  CHECK(data::validatePgnMoves(
      "[Event \"Live Chess\"]\n[Result \"1-0\"]\n\n1. e4 {[%clk 0:05:00]} e5 2. Nf3 Nc6 1-0\n", *eng, &err));
  CHECK_EQ(data::sanitizePgnMovetext(
               "[Event \"Live Chess\"]\n\n1. e4 {[%clk 0:05:00]} e5 1-0\n"),
           std::string("e4 e5"));

  // Every bundled sample game must replay cleanly through Stockfish.
  for (const auto& g : ds.games) {
    std::string perr;
    if (!data::validatePgnMoves(g.pgn, *eng, &perr)) {
      CHECK(false);
      std::cerr << "  sample game " << g.uuid << " invalid: " << perr << "\n";
      break;
    }
  }

  // Build examples with a small cap; targets must be real legal moves.
  auto build = data::buildExamples(ds, *eng, 60);
  CHECK(build.ok);
  CHECK(build.examples.size() > 4);
  CHECK(build.examples.size() <= 60);
  CHECK(build.gamesUsed >= 1);
  for (const auto& e : build.examples) {
    CHECK(!e.legalMoves.empty());
    CHECK(e.target < e.legalMoves.size());
    CHECK(rules::decodeMove(e.legalMoves[e.target]).size() >= 4);
    CHECK(e.fen.find(' ') != std::string::npos);
  }
  CHECK(build.truncated);

  // Cancellation via progress callback.
  auto cancelledBuild = data::buildExamples(ds, *eng, 60, [](int done, int, int) { return done < 1; });
  CHECK(cancelledBuild.cancelled);
  CHECK(!cancelledBuild.ok);

  // Invalid PGNs are reported per game.
  data::Dataset bad = ds;
  bad.games.resize(1);
  bad.games[0].pgn = "e4 e5 Ke3";
  auto badBuild = data::buildExamples(bad, *eng, 60);
  CHECK(!badBuild.ok || badBuild.examples.empty());
  CHECK(!badBuild.errors.empty());
}

// ===========================================================================
// Store (datasets, models, checkpoints, history, stats)
// ===========================================================================
TEST(store_roundtrip_models_datasets_checkpoints_stats) {
  fs::path dir = fs::temp_directory_path() / ("openknight_unit_store_" + util::randomHex(6));
  app::Store store(dir.string(), sourceDir());
  std::string err;
  CHECK(store.init(&err));
  CHECK(fs::exists(dir));
  CHECK(app::Store::validId("mdl_abc123"));
  CHECK(!app::Store::validId("../escape"));
  CHECK(!app::Store::validId(""));
  CHECK(!app::Store::validId("mdl_bad.id"));

  // Dataset
  data::Dataset ds;
  CHECK(data::datasetFromJson(minimalDatasetJson(), ds, &err));
  std::string dsId;
  CHECK(store.saveDataset(ds, dsId, &err));
  CHECK(dsId.rfind("ds_", 0) == 0);
  auto list = store.listDatasets();
  CHECK_EQ(list.size(), size_t(1));
  CHECK_EQ(list[0].id, dsId);
  CHECK_EQ(list[0].games, 1);
  data::Dataset loadedDs;
  CHECK(store.loadDataset(dsId, loadedDs, &err));
  CHECK_EQ(loadedDs.games.size(), size_t(1));
  CHECK_EQ(loadedDs.player, std::string("Alice"));
  CHECK(fs::exists(store.datasetPath(dsId)));

  // Model + reload from disk with a fresh Store
  style::StyleModel model = makeModel(8);
  model.meta.name = "Stored model";
  model.meta.player = "Alice";
  std::string modelId;
  CHECK(store.addModel(model, modelId, &err));
  CHECK(modelId.rfind("mdl_", 0) == 0);
  CHECK(store.getModel(modelId) != nullptr);
  app::Store store2(dir.string(), sourceDir());
  CHECK(store2.init(&err));
  std::vector<std::string> warnings;
  CHECK(store2.loadModelsFromDisk(&warnings));
  CHECK_EQ(store2.listModels().size(), size_t(1));
  CHECK_EQ(store2.listModels()[0].id, modelId);
  CHECK(!store2.listModels()[0].checksum.empty());
  CHECK(store2.getModel(modelId) != nullptr);

  // Corrupt model file on disk is ignored with a warning rather than crashing.
  {
    std::string mp = store2.modelPath(modelId);
    std::string bytes = readTextFile(mp);
    bytes[bytes.size() / 2] ^= 0x33;
    std::ofstream f(mp, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
  app::Store store3(dir.string(), sourceDir());
  CHECK(store3.init(&err));
  std::vector<std::string> warnings2;
  store3.loadModelsFromDisk(&warnings2);
  CHECK_EQ(store3.listModels().size(), size_t(0));
  CHECK(!warnings2.empty());

  // Checkpoint
  style::Checkpoint ck;
  ck.name = "Unit checkpoint";
  ck.createdAt = util::nowIso8601();
  ck.player = "Alice";
  ck.datasetName = "Unit test dataset";
  ck.datasetGames = 1;
  style::TrainConfig cfg;
  cfg.epochs = 12;
  cfg.hidden = 8;
  ck.config = cfg;
  ck.state.epochsDone = 3;
  ck.model = model;
  ck.adam.reset(model);
  ck.adam.step = 5;
  ck.examples = syntheticExamples();
  ck.examples.resize(4);
  // A checkpoint whose config hidden size disagrees with the weights is rejected
  // instead of being written as an unloadable file.
  {
    style::Checkpoint broken = ck;
    broken.config.hidden = 16;
    std::string badErr;
    CHECK(style::serializeCheckpoint(broken, &badErr).empty());
    CHECK(badErr.find("hidden") != std::string::npos);
  }
  std::string ckId;
  CHECK(store.saveCheckpoint(ck, ckId, &err));
  CHECK(ckId.rfind("ck_", 0) == 0);
  style::Checkpoint ckOut;
  CHECK(store.loadCheckpoint(ckId, ckOut, &err));
  CHECK_EQ(ckOut.state.epochsDone, 3);
  CHECK_EQ(ckOut.config.epochs, 12);
  CHECK_EQ(ckOut.examples.size(), size_t(4));
  CHECK_EQ(ckOut.adam.step, int64_t(5));
  auto ckList = store.listCheckpoints();
  CHECK_EQ(ckList.size(), size_t(1));
  CHECK_EQ(ckList[0].epochsDone, 3);
  CHECK_EQ(ckList[0].targetEpochs, 12);
  CHECK_EQ(ckList[0].examples, 4);

  // Stats + history
  json record = {{"gameId", "g_unit1"}, {"modelId", modelId}, {"modelName", "Stored model"}, {"botResult", "win"},
                 {"practice", false}, {"settings", {{"strength", 7}, {"randomness", 0.6}, {"analysisDepth", 8}}},
                 {"timeControl", {{"initialSec", 300}, {"incrementSec", 0}}}};
  CHECK(store.addCompletedGame(record, &err));
  json found;
  CHECK(store.findGameRecord("g_unit1", found));
  CHECK_EQ(found.value("gameId", std::string("")), std::string("g_unit1"));
  CHECK(!store.findGameRecord("g_missing", found));
  CHECK_EQ(store.statsRecords().size(), size_t(1));

  app::TrainingHistoryEntry h;
  h.id = "th_unit";
  h.startedAt = util::nowIso8601();
  h.finishedAt = h.startedAt;
  h.state = "completed";
  h.modelId = modelId;
  h.epochsDone = 3;
  store.addTrainingHistory(h);
  auto hist = store.trainingHistory();
  CHECK_EQ(hist.size(), size_t(1));
  CHECK_EQ(hist[0].modelId, modelId);

  // Deletions
  CHECK(store.deleteCheckpoint(ckId, &err));
  CHECK(!fs::exists(store.checkpointPath(ckId)));
  CHECK(!store.deleteCheckpoint(ckId, &err));
  CHECK(store.deleteDataset(dsId, &err));
  CHECK(!store.deleteDataset(dsId, &err));

  // Persistence of stats across a fresh Store instance.
  app::Store store4(dir.string(), sourceDir());
  CHECK(store4.init(&err));
  CHECK_EQ(store4.statsRecords().size(), size_t(1));
  CHECK_EQ(store4.trainingHistory().size(), size_t(1));

  std::error_code ec;
  fs::remove_all(dir, ec);
}

// ===========================================================================
// Bundled sample model file
// ===========================================================================
TEST(bundled_sample_model_loads_and_scores) {
  REQUIRE_ENGINE();
  std::string path = (fs::path(sourceDir()) / "samples" / "sample_model.oknm").string();
  std::string bytes = readTextFile(path);
  CHECK(bytes.size() > 100);
  CHECK(bytes.size() <= style::kMaxModelBytes);
  style::StyleModel model;
  std::string err;
  CHECK(style::deserializeModel(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), model, &err));
  CHECK(model.wellFormed());
  CHECK_EQ(model.meta.player, std::string("SamplePlayer"));
  CHECK(model.hidden >= 8 && model.hidden <= style::kMaxHidden);
  CHECK(model.meta.trainingExamples > 0);

  engine::PositionInfo info;
  CHECK(eng->inspect(engine::kStartFen, {}, info, &err));
  auto scores = style::scoreMoves(model, engine::kStartFen, info.legalMoves, 0);
  CHECK_EQ(scores.size(), info.legalMoves.size());
  // Deterministic argmax / sampling over legal moves only.
  std::mt19937_64 rng(1234);
  int idx = style::chooseMoveIndex(scores, 1.0, rng);
  CHECK(idx >= 0 && idx < static_cast<int>(info.legalMoves.size()));
}
