#include "rules.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace rules {

int squareFromName(const std::string& name) {
  if (name.size() != 2) return -1;
  int f = name[0] - 'a', r = name[1] - '1';
  if (f < 0 || f > 7 || r < 0 || r > 7) return -1;
  return r * 8 + f;
}

std::string squareName(int sq) {
  if (sq < 0 || sq > 63) return "--";
  std::string s;
  s += static_cast<char>('a' + (sq & 7));
  s += static_cast<char>('1' + (sq >> 3));
  return s;
}

Board parseBoard(const std::string& fen) {
  Board b;
  b.cells.fill('.');
  std::istringstream in(fen);
  std::string placement, side, castling, ep;
  in >> placement >> side >> castling >> ep >> b.halfmove >> b.fullmove;
  int rank = 7, file = 0;
  for (char c : placement) {
    if (c == '/') {
      --rank;
      file = 0;
    } else if (c >= '1' && c <= '8') {
      file += c - '0';
    } else {
      if (rank >= 0 && rank < 8 && file >= 0 && file < 8) b.cells[rank * 8 + file] = c;
      ++file;
    }
  }
  b.side = side.empty() ? 'w' : side[0];
  if (ep != "-" && ep.size() == 2) b.epSquare = squareFromName(ep);
  if (b.fullmove < 1) b.fullmove = 1;
  return b;
}

char pieceAt(const Board& b, int sq) {
  if (sq < 0 || sq > 63) return '.';
  return b.cells[sq];
}

bool whitePiece(char c) { return c >= 'A' && c <= 'Z'; }
bool blackPiece(char c) { return c >= 'a' && c <= 'z'; }

std::string normalizeFenKey(const std::string& fen) {
  std::istringstream in(fen);
  std::string a, b, c, d;
  in >> a >> b >> c >> d;
  return a + " " + b + " " + c + " " + d;
}

bool isCaptureMove(const Board& b, const std::string& uci) {
  if (uci.size() < 4) return false;
  int from = squareFromName(uci.substr(0, 2));
  int to = squareFromName(uci.substr(2, 2));
  if (from < 0 || to < 0) return false;
  if (b.cells[to] != '.') return true;
  char p = b.cells[from];
  if ((p == 'P' || p == 'p') && (from & 7) != (to & 7) && to == b.epSquare) return true;
  return false;
}

std::string sanFor(const engine::PositionInfo& before, const std::string& uci, const engine::PositionInfo& after) {
  if (uci.size() < 4) return uci;
  Board b = parseBoard(before.fen);
  int from = squareFromName(uci.substr(0, 2));
  int to = squareFromName(uci.substr(2, 2));
  if (from < 0 || to < 0) return uci;
  char p = b.cells[from];
  char up = static_cast<char>(std::toupper(static_cast<unsigned char>(p)));
  char promo = uci.size() == 5 ? static_cast<char>(std::toupper(static_cast<unsigned char>(uci[4]))) : 0;
  int ff = from & 7, fr = from >> 3, tf = to & 7, tr = to >> 3;

  std::string san;
  if (up == 'K' && std::abs(tf - ff) == 2) {
    san = tf > ff ? "O-O" : "O-O-O";
  } else {
    bool capture = isCaptureMove(b, uci);
    if (up == 'P') {
      if (capture) {
        san += static_cast<char>('a' + ff);
        san += 'x';
      }
      san += squareName(to);
      if (promo) {
        san += '=';
        san += promo;
      }
    } else {
      san += up;
      bool need = false, sameFile = false, sameRank = false;
      for (const auto& other : before.legalMoves) {
        if (other == uci || other.size() < 4) continue;
        if (other.substr(2, 2) != uci.substr(2, 2)) continue;
        int of = squareFromName(other.substr(0, 2));
        if (of < 0) continue;
        char op = b.cells[of];
        if (static_cast<char>(std::toupper(static_cast<unsigned char>(op))) != up) continue;
        need = true;
        if ((of & 7) == ff) sameFile = true;
        if ((of >> 3) == fr) sameRank = true;
      }
      if (need) {
        if (!sameFile) {
          san += static_cast<char>('a' + ff);
        } else if (!sameRank) {
          san += static_cast<char>('1' + fr);
        } else {
          san += static_cast<char>('a' + ff);
          san += static_cast<char>('1' + fr);
        }
      }
      if (capture) san += 'x';
      san += squareName(to);
    }
  }
  if (after.inCheck) san += after.legalMoves.empty() ? '#' : '+';
  (void)tr;
  return san;
}

std::optional<std::string> uciFromSan(const engine::PositionInfo& info, const std::string& rawSan) {
  // Clean the token.
  std::string san;
  for (char c : rawSan) {
    if (std::isspace(static_cast<unsigned char>(c))) continue;
    if (c == '+' || c == '#' || c == '!' || c == '?') continue;
    if (c == '0') c = 'O';
    san += c;
  }
  auto epPos = san.find("e.p.");
  if (epPos != std::string::npos) san.erase(epPos);
  if (san.empty()) return std::nullopt;

  Board b = parseBoard(info.fen);

  auto castle = [&](bool kingside) -> std::optional<std::string> {
    for (const auto& m : info.legalMoves) {
      int from = squareFromName(m.substr(0, 2));
      int to = squareFromName(m.substr(2, 2));
      if (from < 0 || to < 0) continue;
      char p = b.cells[from];
      if (std::toupper(static_cast<unsigned char>(p)) != 'K') continue;
      int df = (to & 7) - (from & 7);
      if (kingside ? df == 2 : df == -2) return m;
    }
    return std::nullopt;
  };
  if (san == "O-O" || san == "O-O-O") return castle(san == "O-O");
  if (san.rfind("O-O", 0) == 0 && san.size() >= 4) {
    // Tolerate something appended after castling notation.
    if (san.rfind("O-O-O", 0) == 0) return castle(false);
    return castle(true);
  }

  char piece = 'P';
  size_t idx = 0;
  if (san[0] == 'N' || san[0] == 'B' || san[0] == 'R' || san[0] == 'Q' || san[0] == 'K') {
    piece = san[0];
    idx = 1;
  }
  std::string rest = san.substr(idx);
  char promo = 0;
  if (rest.size() >= 2) {
    char last = rest.back();
    if (last == 'N' || last == 'B' || last == 'R' || last == 'Q') {
      // Promotion letter (must be after a destination square).
      if (rest.size() >= 3) {
        promo = last;
        rest.pop_back();
        if (!rest.empty() && rest.back() == '=') rest.pop_back();
      }
    }
  }
  bool captureFlag = false;
  std::string disambig;
  std::string dest;
  auto xPos = rest.find('x');
  if (xPos != std::string::npos) {
    captureFlag = true;
    disambig = rest.substr(0, xPos);
    dest = rest.substr(xPos + 1);
  } else {
    if (rest.size() < 2) return std::nullopt;
    dest = rest.substr(rest.size() - 2);
    disambig = rest.substr(0, rest.size() - 2);
  }
  int to = squareFromName(dest);
  if (to < 0) return std::nullopt;
  int disFile = -1, disRank = -1;
  for (char c : disambig) {
    if (c >= 'a' && c <= 'h') disFile = c - 'a';
    else if (c >= '1' && c <= '8') disRank = c - '1';
    else return std::nullopt;
  }

  std::vector<std::string> matches;
  for (const auto& m : info.legalMoves) {
    if (m.size() < 4) continue;
    int from = squareFromName(m.substr(0, 2));
    int mto = squareFromName(m.substr(2, 2));
    if (from < 0 || mto != to) continue;
    char p = b.cells[from];
    if (std::toupper(static_cast<unsigned char>(p)) != piece) continue;
    if (disFile >= 0 && (from & 7) != disFile) continue;
    if (disRank >= 0 && (from >> 3) != disRank) continue;
    char mp = m.size() == 5 ? static_cast<char>(std::toupper(static_cast<unsigned char>(m[4]))) : 0;
    if (promo || mp) {
      if (promo != mp) continue;
    }
    if (isCaptureMove(b, m) != captureFlag) continue;
    matches.push_back(m);
  }
  if (matches.size() != 1) return std::nullopt;
  return matches[0];
}

uint16_t encodeMove(const std::string& uci) {
  if (uci.size() < 4) return 0;
  int from = squareFromName(uci.substr(0, 2));
  int to = squareFromName(uci.substr(2, 2));
  if (from < 0 || to < 0) return 0;
  uint16_t promo = 0;
  if (uci.size() == 5) {
    switch (std::tolower(static_cast<unsigned char>(uci[4]))) {
      case 'n': promo = 1; break;
      case 'b': promo = 2; break;
      case 'r': promo = 3; break;
      case 'q': promo = 4; break;
      default: break;
    }
  }
  return static_cast<uint16_t>(from | (to << 6) | (promo << 12));
}

std::string decodeMove(uint16_t code) {
  int from = code & 63;
  int to = (code >> 6) & 63;
  int promo = (code >> 12) & 7;
  std::string s = squareName(from) + squareName(to);
  static const char promoChars[] = " nbrq";
  if (promo >= 1 && promo <= 4) s += promoChars[promo];
  return s;
}

bool insufficientMaterial(const Board& b) {
  int knights = 0, bishops = 0;
  int bishopColor = -1;
  for (int sq = 0; sq < 64; ++sq) {
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(b.cells[sq])));
    if (c == '.') continue;
    if (c == 'p' || c == 'r' || c == 'q') return false;
    if (c == 'n') ++knights;
    if (c == 'b') {
      ++bishops;
      int col = ((sq & 7) + (sq >> 3)) & 1;
      if (bishopColor == -1) bishopColor = col;
      else if (bishopColor != col) return false;  // bishops on both colours
    }
  }
  if (knights + bishops <= 1) return true;
  if (knights == 0 && bishops >= 2) return true;  // all bishops on one colour
  return false;
}

std::vector<std::string> tokenizePgnMoves(const std::string& movetext) {
  // Remove comments { ... }, variations ( ... ), line comments ; ... and % lines.
  std::string cleaned;
  int braceDepth = 0, parenDepth = 0;
  bool lineComment = false;
  bool lineOnlyWhitespace = true;
  for (size_t i = 0; i < movetext.size(); ++i) {
    char c = movetext[i];
    if (lineComment) {
      if (c == '\n') {
        lineComment = false;
        lineOnlyWhitespace = true;
      } else {
        continue;
      }
    }
    // PGN tag pairs at the start of a line, e.g. [Event "Live Chess"].
    // Chess.com returns full PGN including headers; a leading '[' cannot be
    // part of SAN, so skip the whole tag pair (respecting quoted values).
    if (braceDepth == 0 && parenDepth == 0 && c == '[' && lineOnlyWhitespace) {
      bool inQuote = false;
      while (++i < movetext.size()) {
        char t = movetext[i];
        if (t == '\\' && inQuote && i + 1 < movetext.size()) {
          ++i;
          continue;
        }
        if (t == '"') inQuote = !inQuote;
        else if (t == ']' && !inQuote) break;
      }
      cleaned += ' ';
      lineOnlyWhitespace = false;
      continue;
    }
    if (c == '\n') {
      lineOnlyWhitespace = true;
    } else if (c != ' ' && c != '\t' && c != '\r') {
      lineOnlyWhitespace = false;
    }
    if (braceDepth > 0) {
      if (c == '}') --braceDepth;
      continue;
    }
    if (parenDepth > 0) {
      if (c == '(') ++parenDepth;
      else if (c == ')') --parenDepth;
      continue;
    }
    if (c == '{') {
      ++braceDepth;
      cleaned += ' ';
      continue;
    }
    if (c == '(') {
      ++parenDepth;
      cleaned += ' ';
      continue;
    }
    if (c == ';') {
      lineComment = true;
      continue;
    }
    if (c == '%' && (i == 0 || movetext[i - 1] == '\n')) {
      lineComment = true;
      continue;
    }
    cleaned += c;
  }

  std::vector<std::string> tokens;
  std::istringstream in(cleaned);
  std::string tok;
  while (in >> tok) {
    if (tok == "1-0" || tok == "0-1" || tok == "1/2-1/2" || tok == "*") break;
    if (tok[0] == '$') continue;
    if (tok == "e.p." || tok == "...") continue;
    // Strip leading move numbers such as "1.", "12...", "3.e4".
    size_t i = 0;
    while (i < tok.size() && (std::isdigit(static_cast<unsigned char>(tok[i])) || tok[i] == '.')) {
      // Stop at "0" that is part of castling ("0-0").
      if (tok[i] == '0' && i + 1 < tok.size() && tok[i + 1] == '-') break;
      ++i;
    }
    if (i > 0) {
      tok = tok.substr(i);
      if (tok.empty()) continue;
    }
    // Strip trailing annotation glyphs.
    while (!tok.empty() && (tok.back() == '!' || tok.back() == '?')) tok.pop_back();
    if (tok.empty()) continue;
    tokens.push_back(tok);
  }
  return tokens;
}

}  // namespace rules
