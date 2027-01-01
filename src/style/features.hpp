// Position/move feature extraction for the player-style model.
// Features describe the move and simple board context (no engine evaluation
// is used, so the style model stays independent from Stockfish's evaluation).
#pragma once

#include <string>
#include <vector>

namespace style {

constexpr int kFeatureDim = 194;
constexpr int kMaxNonZero = 24;

struct Features {
  int idx[kMaxNonZero];
  int count = 0;

  void add(int i) {
    if (count < kMaxNonZero) idx[count++] = i;
  }
};

// Builds the features of legalMoves[moveIndex] at the position given by FEN.
// playerColor: 0 = white, 1 = black (colour of the imitated player / bot).
Features buildFeatures(const std::string& fen, const std::vector<std::string>& legalMoves, int moveIndex, int playerColor);

// Builds features for every legal move at the position (more efficient than
// calling buildFeatures repeatedly because the board is parsed once).
std::vector<Features> buildAllFeatures(const std::string& fen, const std::vector<std::string>& legalMoves, int playerColor);

const char* featureGroupName(int featureIndex);

}  // namespace style
