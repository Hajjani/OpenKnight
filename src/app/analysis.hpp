// Move-quality classification based on Stockfish evaluations.
// Labels are only produced when both the "before" and "after" positions were
// analysed by the engine; otherwise moves stay unclassified.
#pragma once

#include <string>
#include <vector>

#include "engine/uci_engine.hpp"

namespace analysis {

struct Thresholds {
  double best = 0.5;        // win% loss <= best (or engine's top move) -> Best
  double great = 2.0;       // < great -> Great
  double good = 5.0;        // < good -> Good
  double inaccuracy = 10.0; // < inaccuracy -> Inaccuracy
  double mistake = 20.0;    // < mistake -> Mistake, otherwise Blunder
  double brilliant = 2.0;   // max win% loss for a sound sacrifice to be Brilliant
};

// Validates thresholds (must be increasing and within 0..100). Empty = valid.
std::string validateThresholds(const Thresholds& t);

// Win probability (0..100) for the side to move from an engine score.
double winPercent(int scoreCp, int mateIn);

struct ClassifiedMove {
  bool classified = false;
  std::string label = "Unclassified";  // Brilliant|Best|Great|Good|Book|Inaccuracy|Mistake|Blunder
  double loss = 0.0;                   // win% points lost vs. the engine's best move
  double winBefore = 0.0;              // mover's win% before the move (engine best)
  double winAfter = 0.0;               // mover's win% after the played move
  int cpBefore = 0;                    // centipawns, mover perspective
  int cpAfter = 0;
  int mateBefore = 0;
  int mateAfter = 0;
  std::string bestUci;
  std::string bestSan;
  int depth = 0;                       // minimum analysis depth of before/after
  bool sacrifice = false;
  bool book = false;
};

// `before` is the analysis of the position before the move (side to move =
// mover). `after` is the analysis of the position after the move (side to
// move = opponent). `book` marks a move that follows the small embedded
// opening book; a book move still requires valid engine analysis.
ClassifiedMove classify(const std::string& playedUci, const engine::Analysis& before, const engine::Analysis& after,
                        bool book, const std::string& fenBefore, const Thresholds& thresholds);

// Heuristic sacrifice detector: the moved piece ends on a square attacked by
// an enemy pawn or a cheaper enemy piece, while capturing less value than it
// risks. It is a heuristic (pins and tactical defences are not resolved).
bool isSacrifice(const std::string& fenBefore, const std::string& uci);

// Small illustrative opening book (UCI lines from the standard start position).
const std::vector<std::string>& bookLines();
bool isBookMove(const std::vector<std::string>& historyBefore, const std::string& uci);

}  // namespace analysis
