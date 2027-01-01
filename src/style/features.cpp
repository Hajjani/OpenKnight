#include "features.hpp"

#include <algorithm>
#include <cctype>

#include "engine/rules.hpp"

namespace style {

namespace {
// Feature layout (must match docs/FILE_FORMATS.md):
//   [0,6)     moving piece type (P,N,B,R,Q,K)
//   [6,13)    captured piece type (P,N,B,R,Q,K,none)
//   [13,18)   promotion piece (none,N,B,R,Q)
//   [18,82)   from square (a1..h8)
//   [82,146)  to square (a1..h8)
//   [146,154) flags: capture, en-passant, castle, double-push, promotion, pawn, development, centre-pawn
//   [154,169) delta file (-7..7)
//   [169,184) delta rank (-7..7)
//   [184,186) side to move (white,black)
//   [186,188) imitated player colour (white,black)
//   [188,191) ply bucket (opening<=16, middle<=60, endgame)
//   [191,194) material phase (high>=14, medium>=6, low)
constexpr int kPiece = 0;
constexpr int kCaptured = 6;
constexpr int kPromo = 13;
constexpr int kFrom = 18;
constexpr int kTo = 82;
constexpr int kFlags = 146;
constexpr int kDf = 154;
constexpr int kDr = 169;
constexpr int kSide = 184;
constexpr int kPlayerColor = 186;
constexpr int kPlyBucket = 188;
constexpr int kPhase = 191;

int pieceTypeIndex(char p) {
  switch (std::tolower(static_cast<unsigned char>(p))) {
    case 'p': return 0;
    case 'n': return 1;
    case 'b': return 2;
    case 'r': return 3;
    case 'q': return 4;
    case 'k': return 5;
    default: return -1;
  }
}

int promoIndex(char p) {
  switch (p) {
    case 'n': return 1;
    case 'b': return 2;
    case 'r': return 3;
    case 'q': return 4;
    default: return 0;
  }
}

int materialPhase(const rules::Board& b) {
  int score = 0;
  for (char p : b.cells) {
    switch (std::tolower(static_cast<unsigned char>(p))) {
      case 'n': case 'b': score += 1; break;
      case 'r': score += 2; break;
      case 'q': score += 4; break;
      default: break;
    }
  }
  if (score >= 14) return 0;
  if (score >= 6) return 1;
  return 2;
}

void buildForMove(const rules::Board& b, int side, int playerColor, int plyBucket, int phase, const std::string& uci,
                  Features& f) {
  f.count = 0;
  if (uci.size() < 4) return;
  int from = rules::squareFromName(uci.substr(0, 2));
  int to = rules::squareFromName(uci.substr(2, 4));
  if (from < 0 || to < 0) return;
  int ff = from & 7, fr = from >> 3, tf = to & 7, tr = to >> 3;
  char pc = b.cells[from];
  char up = static_cast<char>(std::toupper(static_cast<unsigned char>(pc)));
  int pt = pieceTypeIndex(pc);
  if (pt < 0) return;

  f.add(kPiece + pt);

  // Captured piece (including en passant and none).
  char cap = b.cells[to];
  bool ep = false;
  if (cap == '.' && up == 'P' && ff != tf && to == b.epSquare) {
    int capSq = to + (side == 0 ? -8 : 8);
    cap = b.cells[capSq];
    ep = true;
  }
  int capIdx = (cap == '.') ? 6 : pieceTypeIndex(cap);
  if (capIdx < 0) capIdx = 6;
  f.add(kCaptured + capIdx);

  bool capture = capIdx != 6;
  int promo = uci.size() == 5 ? promoIndex(uci[4]) : 0;
  f.add(kPromo + promo);
  f.add(kFrom + from);
  f.add(kTo + to);

  bool castle = (up == 'K' && std::abs(tf - ff) == 2);
  bool dbl = (up == 'P' && std::abs(tr - fr) == 2);
  bool pawn = (up == 'P');
  bool development = ((up == 'N' || up == 'B') && ((side == 0 && fr == 0) || (side == 1 && fr == 7)));
  bool centerPawn = (up == 'P' && (ff == 3 || ff == 4) && ((side == 0 && fr == 1) || (side == 1 && fr == 6)));
  if (capture) f.add(kFlags + 0);
  if (ep) f.add(kFlags + 1);
  if (castle) f.add(kFlags + 2);
  if (dbl) f.add(kFlags + 3);
  if (promo) f.add(kFlags + 4);
  if (pawn) f.add(kFlags + 5);
  if (development) f.add(kFlags + 6);
  if (centerPawn) f.add(kFlags + 7);

  f.add(kDf + (tf - ff + 7));
  f.add(kDr + (tr - fr + 7));
  f.add(kSide + side);
  f.add(kPlayerColor + (playerColor == 1 ? 1 : 0));
  f.add(kPlyBucket + plyBucket);
  f.add(kPhase + phase);
}
}  // namespace

Features buildFeatures(const std::string& fen, const std::vector<std::string>& legalMoves, int moveIndex, int playerColor) {
  Features f;
  if (moveIndex < 0 || moveIndex >= static_cast<int>(legalMoves.size())) return f;
  rules::Board b = rules::parseBoard(fen);
  int side = b.side == 'b' ? 1 : 0;
  int ply = (std::max(1, b.fullmove) - 1) * 2 + (side == 1 ? 1 : 0);
  int bucket = ply <= 16 ? 0 : (ply <= 60 ? 1 : 2);
  buildForMove(b, side, playerColor, bucket, materialPhase(b), legalMoves[moveIndex], f);
  return f;
}

std::vector<Features> buildAllFeatures(const std::string& fen, const std::vector<std::string>& legalMoves, int playerColor) {
  std::vector<Features> out(legalMoves.size());
  rules::Board b = rules::parseBoard(fen);
  int side = b.side == 'b' ? 1 : 0;
  int ply = (std::max(1, b.fullmove) - 1) * 2 + (side == 1 ? 1 : 0);
  int bucket = ply <= 16 ? 0 : (ply <= 60 ? 1 : 2);
  int phase = materialPhase(b);
  for (size_t i = 0; i < legalMoves.size(); ++i) {
    buildForMove(b, side, playerColor, bucket, phase, legalMoves[i], out[i]);
  }
  return out;
}

const char* featureGroupName(int featureIndex) {
  if (featureIndex < 6) return "moving_piece";
  if (featureIndex < 13) return "captured_piece";
  if (featureIndex < 18) return "promotion";
  if (featureIndex < 82) return "from_square";
  if (featureIndex < 146) return "to_square";
  if (featureIndex < 154) return "flags";
  if (featureIndex < 169) return "delta_file";
  if (featureIndex < 184) return "delta_rank";
  if (featureIndex < 186) return "side_to_move";
  if (featureIndex < 188) return "player_color";
  if (featureIndex < 191) return "ply_bucket";
  if (featureIndex < 194) return "material_phase";
  return "unknown";
}

}  // namespace style
