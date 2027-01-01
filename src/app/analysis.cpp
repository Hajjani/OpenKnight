#include "app/analysis.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>

#include "engine/rules.hpp"

namespace analysis {

std::string validateThresholds(const Thresholds& t) {
  auto inRange = [](double v) { return std::isfinite(v) && v >= 0.0 && v <= 100.0; };
  if (!inRange(t.best) || !inRange(t.great) || !inRange(t.good) || !inRange(t.inaccuracy) || !inRange(t.mistake) ||
      !inRange(t.brilliant)) {
    return "thresholds must be between 0 and 100";
  }
  if (!(t.best <= t.great && t.great <= t.good && t.good <= t.inaccuracy && t.inaccuracy <= t.mistake)) {
    return "thresholds must be non-decreasing: best <= great <= good <= inaccuracy <= mistake";
  }
  if (t.brilliant > t.great) return "brilliant threshold must not exceed the great threshold";
  return "";
}

double winPercent(int scoreCp, int mateIn) {
  if (mateIn > 0) return 100.0;
  if (mateIn < 0) return 0.0;
  double cp = static_cast<double>(scoreCp);
  // Logistic win-probability model (same constant as the Lichess accuracy
  // metric, itself derived from Stockfish win probabilities).
  return 50.0 + 50.0 * (2.0 / (1.0 + std::exp(-0.00368208 * cp)) - 1.0);
}

namespace {
int pieceValue(char p) {
  switch (std::tolower(static_cast<unsigned char>(p))) {
    case 'p': return 100;
    case 'n': return 320;
    case 'b': return 330;
    case 'r': return 500;
    case 'q': return 900;
    case 'k': return 20000;
    default: return 0;
  }
}

}  // namespace

bool isSacrifice(const std::string& fenBefore, const std::string& uci) {
  if (uci.size() < 4) return false;
  rules::Board b = rules::parseBoard(fenBefore);
  int from = rules::squareFromName(uci.substr(0, 2));
  int to = rules::squareFromName(uci.substr(2, 4));
  if (from < 0 || to < 0) return false;
  char moving = b.cells[from];
  if (moving == '.') return false;
  bool moverWhite = rules::whitePiece(moving);
  char up = static_cast<char>(std::toupper(static_cast<unsigned char>(moving)));
  char promo = uci.size() == 5 ? static_cast<char>(std::toupper(static_cast<unsigned char>(uci[4]))) : 0;

  // Board after the move (for attacker detection).
  rules::Board after = b;
  after.cells[from] = '.';
  int capturedValue = 0;
  if (after.cells[to] != '.') {
    capturedValue = pieceValue(after.cells[to]);
  } else if (up == 'P' && (from & 7) != (to & 7) && to == b.epSquare) {
    int capSq = to + (moverWhite ? -8 : 8);
    capturedValue = pieceValue(after.cells[capSq]);
    after.cells[capSq] = '.';
  }
  after.cells[to] = promo ? static_cast<char>(moverWhite ? promo : std::tolower(static_cast<unsigned char>(promo))) : moving;
  int movedValue = pieceValue(after.cells[to]);
  if (movedValue <= capturedValue) return false;

  // Determine if any attacker of the destination is cheaper than the moved piece.
  // attackedBy tells us whether the square is attacked at all; to test cheap
  // attackers specifically, check pawn attacks and rays to cheaper pieces.
  bool enemyWhite = !moverWhite;
  // Pawn attacker is always cheaper than any non-pawn; for a promoted piece it is cheaper too.
  auto isEnemy = [&](char c) {
    if (c == '.') return false;
    return enemyWhite ? std::isupper(static_cast<unsigned char>(c)) != 0
                      : std::islower(static_cast<unsigned char>(c)) != 0;
  };
  int f = to & 7, r = to >> 3;
  // Enemy pawns
  int pr = enemyWhite ? r - 1 : r + 1;
  if (pr >= 0 && pr < 8) {
    for (int df : {-1, 1}) {
      int pf = f + df;
      if (pf >= 0 && pf < 8) {
        char c = after.cells[pr * 8 + pf];
        if (isEnemy(c) && std::tolower(static_cast<unsigned char>(c)) == 'p' && pieceValue(c) < movedValue) return true;
      }
    }
  }
  // Enemy knights
  static const int kdf[8] = {1, 2, 2, 1, -1, -2, -2, -1};
  static const int kdr[8] = {2, 1, -1, -2, -2, -1, 1, 2};
  for (int i = 0; i < 8; ++i) {
    int nf = f + kdf[i], nr = r + kdr[i];
    if (nf >= 0 && nf < 8 && nr >= 0 && nr < 8) {
      char c = after.cells[nr * 8 + nf];
      if (isEnemy(c) && std::tolower(static_cast<unsigned char>(c)) == 'n' && pieceValue(c) < movedValue) return true;
    }
  }
  // Sliding pieces: first enemy piece on each ray may attack if it is a
  // bishop/rook/queen and cheaper than the moved piece.
  static const int bdf[4] = {1, 1, -1, -1}, bdr[4] = {1, -1, 1, -1};
  static const int rdf[4] = {1, -1, 0, 0}, rdr[4] = {0, 0, 1, -1};
  for (int i = 0; i < 4; ++i) {
    int cf = f + bdf[i], cr = r + bdr[i];
    while (cf >= 0 && cf < 8 && cr >= 0 && cr < 8) {
      char c = after.cells[cr * 8 + cf];
      if (c != '.') {
        char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (isEnemy(c) && (lc == 'b' || lc == 'q') && pieceValue(c) < movedValue) return true;
        break;
      }
      cf += bdf[i];
      cr += bdr[i];
    }
    cf = f + rdf[i];
    cr = r + rdr[i];
    while (cf >= 0 && cf < 8 && cr >= 0 && cr < 8) {
      char c = after.cells[cr * 8 + cf];
      if (c != '.') {
        char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (isEnemy(c) && (lc == 'r' || lc == 'q') && pieceValue(c) < movedValue) return true;
        break;
      }
      cf += rdf[i];
      cr += rdr[i];
    }
  }
  return false;
}

ClassifiedMove classify(const std::string& playedUci, const engine::Analysis& before, const engine::Analysis& after,
                        bool book, const std::string& fenBefore, const Thresholds& th) {
  ClassifiedMove out;
  if (!before.valid || !after.valid || before.bestMove.empty()) return out;
  out.classified = true;
  out.winBefore = winPercent(before.scoreCp, before.mateIn);
  out.winAfter = 100.0 - winPercent(after.scoreCp, after.mateIn);
  out.loss = std::max(0.0, out.winBefore - out.winAfter);
  out.cpBefore = before.scoreCp;
  out.cpAfter = -after.scoreCp;
  out.mateBefore = before.mateIn;
  out.mateAfter = -after.mateIn;
  out.bestUci = before.bestMove;
  out.depth = std::min(before.depth, after.depth);
  if (out.depth <= 0) out.depth = std::max(before.depth, after.depth);
  bool isTop = playedUci == before.bestMove;
  out.sacrifice = isSacrifice(fenBefore, playedUci);
  out.book = book;

  if (book) {
    out.label = "Book";
  } else if (out.sacrifice && out.loss <= th.brilliant && (isTop || out.loss <= th.great)) {
    out.label = "Brilliant";
  } else if (isTop || out.loss <= th.best) {
    out.label = "Best";
  } else if (out.loss < th.great) {
    out.label = "Great";
  } else if (out.loss < th.good) {
    out.label = "Good";
  } else if (out.loss < th.inaccuracy) {
    out.label = "Inaccuracy";
  } else if (out.loss < th.mistake) {
    out.label = "Mistake";
  } else {
    out.label = "Blunder";
  }
  return out;
}

const std::vector<std::string>& bookLines() {
  static const std::vector<std::string> lines = {
      "e2e4 e7e5 g1f3 b8c6 f1b5 a7a6",
      "e2e4 e7e5 g1f3 b8c6 f1c4 f8c5",
      "e2e4 e7e5 g1f3 b8c6 d2d4 e5d4",
      "e2e4 e7e5 g1f3 g8f6 f3e5 d7d6",
      "e2e4 e7e5 f1c4 g8f6 d2d3",
      "e2e4 e7e5 b1c3 g8f6 f1c4",
      "e2e4 c7c5 g1f3 d7d6 d2d4 c5d4 f3d4 g8f6 b1c3",
      "e2e4 c7c5 g1f3 b8c6 d2d4 c5d4 f3d4",
      "e2e4 c7c5 b1c3 b8c6 g1f3",
      "e2e4 e7e6 d2d4 d7d5 b1c3 g8f6",
      "e2e4 c7c6 d2d4 d7d5 b1c3 d5e4",
      "d2d4 d7d5 c2c4 e7e6 b1c3 g8f6",
      "d2d4 d7d5 c2c4 c7c6 g1f3 g8f6",
      "d2d4 d7d5 g1f3 g8f6 c2c4",
      "d2d4 g8f6 c2c4 g7g6 b1c3 f8g7",
      "d2d4 g8f6 c2c4 e7e6 b1c3 f8b4",
      "g1f3 d7d5 d2d4 g8f6 c2c4",
      "c2c4 e7e5 b1c3 g8f6 g1f3",
  };
  return lines;
}

bool isBookMove(const std::vector<std::string>& historyBefore, const std::string& uci) {
  for (const std::string& line : bookLines()) {
    std::istringstream in(line);
    std::vector<std::string> moves;
    std::string m;
    while (in >> m) moves.push_back(m);
    if (historyBefore.size() >= moves.size()) continue;
    bool prefix = true;
    for (size_t i = 0; i < historyBefore.size(); ++i) {
      if (historyBefore[i] != moves[i]) {
        prefix = false;
        break;
      }
    }
    if (prefix && moves[historyBefore.size()] == uci) return true;
  }
  return false;
}

}  // namespace analysis
