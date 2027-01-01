// Notation and small board helpers built on top of Stockfish's legal move
// list. No move generation happens here: SAN <-> UCI matching only inspects
// the legal moves reported by Stockfish and piece placement parsed from FEN.
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "engine/uci_engine.hpp"

namespace rules {

struct Board {
  // cells[sq] is the FEN piece char ('P','n',...) or '.' for empty.
  // sq 0 = a1, sq 63 = h8.
  std::array<char, 64> cells;
  char side = 'w';
  int halfmove = 0;
  int fullmove = 1;
  int epSquare = -1;  // en-passant target square or -1
};

Board parseBoard(const std::string& fen);
char pieceAt(const Board& b, int sq);
bool whitePiece(char c);
bool blackPiece(char c);
int squareFromName(const std::string& name);
std::string squareName(int sq);
std::string normalizeFenKey(const std::string& fen);  // first four FEN fields

// True when the UCI move captures a piece (including en passant).
bool isCaptureMove(const Board& b, const std::string& uci);

// SAN for a legal UCI move. `after` is the PositionInfo after the move (used
// for check / checkmate suffixes).
std::string sanFor(const engine::PositionInfo& before, const std::string& uci, const engine::PositionInfo& after);

// Resolve a SAN token (e.g. "Nf3", "exd5", "O-O", "e8=Q+", "Rad1") against
// the legal move list in `info`.
std::optional<std::string> uciFromSan(const engine::PositionInfo& info, const std::string& san);

// Compact 16-bit move encoding: from(6) | to(6)<<6 | promoCode(3)<<12,
// promoCode: 0 none, 1 knight, 2 bishop, 3 rook, 4 queen.
uint16_t encodeMove(const std::string& uci);
std::string decodeMove(uint16_t code);

// Draw helpers derived from FEN (not move generation).
bool insufficientMaterial(const Board& b);

// Strip PGN comments, variations, NAGs and result tokens into SAN tokens.
// Returns an empty vector for empty input. Unsupported tokens are returned
// as-is so callers can report a parse error.
std::vector<std::string> tokenizePgnMoves(const std::string& movetext);

}  // namespace rules
