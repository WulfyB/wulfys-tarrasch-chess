#include "special.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include "thc.h"

namespace wolf {

const char *specialName(Special s)   { return s == Special::Brilliant ? "Brilliant" : s == Special::Great ? "Great" : ""; }
const char *specialSymbol(Special s) { return s == Special::Brilliant ? "!!" : s == Special::Great ? "!" : ""; }

namespace {

int pieceValue(char p)
{
    switch (std::toupper((unsigned char)p)) {
        case 'P': return 1;
        case 'N': case 'B': return 3;
        case 'R': return 5;
        case 'Q': return 9;
        default:  return 0;
    }
}

const char *pieceName(char p)
{
    switch (std::toupper((unsigned char)p)) {
        case 'P': return "a pawn";
        case 'N': return "a knight";
        case 'B': return "a bishop";
        case 'R': return "a rook";
        case 'Q': return "the queen";
        default:  return "material";
    }
}

// Material of `white` minus the other side.
int materialDiff(const thc::ChessRules &cr, bool white)
{
    int w = 0, b = 0;
    for (int i = 0; i < 64; ++i) {
        char c = cr.squares[i];
        if (c >= 'A' && c <= 'Z') w += pieceValue(c);
        else if (c >= 'a' && c <= 'z') b += pieceValue(c);
    }
    return white ? w - b : b - w;
}

int moverCp(const Score &s, bool white) { return white ? s.ceiledCp() : -s.ceiledCp(); }

std::string pawns(int cp)
{
    char b[32];
    if (cp >= CP_CEILING) return "mating";
    std::snprintf(b, sizeof b, "%+.1f", cp / 100.0);
    return b;
}

std::string squareOf(const std::string &uci) { return uci.size() >= 4 ? uci.substr(2, 2) : std::string(); }

char pieceAt(const thc::ChessRules &cr, const std::string &sq)
{
    if (sq.size() != 2) return ' ';
    int file = sq[0] - 'a', rank = sq[1] - '1';
    if (file < 0 || file > 7 || rank < 0 || rank > 7) return ' ';
    return cr.squares[(7 - rank) * 8 + file];   // thc: a8 = 0, h1 = 63
}

// Can the side to move capture on `sq` and win at least `need` points (with a simple
// "is it defended" check)? Returns the best gain found (0 if none).
int bestCaptureGain(thc::ChessRules cr, const std::string &sq)
{
    thc::MOVELIST list;
    cr.GenLegalMoveList(&list);
    int best = 0;
    char target = pieceAt(cr, sq);
    for (int i = 0; i < list.count; ++i) {
        std::string uci = list.moves[i].TerseOut();
        if (squareOf(uci) != sq) continue;
        char capturer = pieceAt(cr, uci.substr(0, 2));
        thc::ChessRules after = cr;
        after.PlayMove(list.moves[i]);
        // Can the other side take back on that square?
        thc::MOVELIST back;
        after.GenLegalMoveList(&back);
        bool defended = false;
        for (int j = 0; j < back.count; ++j)
            if (squareOf(back.moves[j].TerseOut()) == sq) { defended = true; break; }
        int gain = pieceValue(target) - (defended ? pieceValue(capturer) : 0);
        if (gain > best) best = gain;
    }
    return best;
}

} // namespace

// Developer aid: with WOLF_SPECIAL_DUMP=file set, every judged move's inputs are appended
// to that file, one per line, so rule changes can be replayed in seconds without the engine.
static void dumpInput(const SpecialInput &in)
{
    const char *path = std::getenv("WOLF_SPECIAL_DUMP");
    if (!path || !*path) return;
    FILE *f = std::fopen(path, "a");
    if (!f) return;
    auto sc = [](const Score &s) { return std::string(s.is_mate ? "M" : "C") + std::to_string(s.value); };
    std::string line;
    for (auto &m : in.line) line += m + ",";
    std::fprintf(f, "%s|%s|%s|%s|%s|%d|%s|%d|%s|%d|%d\n", in.fenBefore.c_str(), in.playedUci.c_str(), line.c_str(),
                 sc(in.best).c_str(), sc(in.played).c_str(), in.hasSecond ? 1 : 0, sc(in.second).c_str(),
                 in.isBest ? 1 : 0, in.prevMoveUci.c_str(), in.prevWasCapture ? 1 : 0, in.book ? 1 : 0);
    std::fclose(f);
}

SpecialResult judgeSpecial(const SpecialInput &in)
{
    dumpInput(in);
    SpecialResult res;
    if (in.book || in.playedUci.size() < 4)
        return res;
    thc::ChessRules cr;
    if (!cr.Forsyth(in.fenBefore.c_str()))
        return res;
    bool white = cr.WhiteToPlay();
    thc::Move mv;
    if (!mv.TerseIn(&cr, in.playedUci.c_str()))
        return res;

    int bestCp = moverCp(in.best, white);
    int playedCp = in.isBest ? bestCp : moverCp(in.played, white);
    int loss = bestCp - playedCp;
    if (loss < 0) loss = 0;
    bool onlyMove = false;
    int secondCp = 0;
    if (in.hasSecond) {
        secondCp = moverCp(in.second, white);
        onlyMove = winningChances(bestCp) - winningChances(secondCp) >= kOnlyMoveGap;
    }

    // ---------------- sacrifice?
    int base = materialDiff(cr, white);
    char moved = pieceAt(cr, in.playedUci.substr(0, 2));
    int sacPoints = 0;
    char sacPiece = ' ';
    {
        thc::ChessRules r = cr;
        std::vector<int> deficit;   // after each ply of the line
        std::vector<char> lost;     // piece captured by that ply (if any)
        bool ended = false;         // the line stops because the game is over (mate/stalemate)
        for (size_t k = 0; k < in.line.size() && k < 10; ++k) {
            thc::Move m;
            if (!m.TerseIn(&r, in.line[k].c_str())) break;
            lost.push_back(pieceAt(r, squareOf(in.line[k])));
            r.PlayMove(m);
            deficit.push_back(base - materialDiff(r, white));
            thc::TERMINAL t = thc::NOT_TERMINAL;
            r.Evaluate(t);
            if (t != thc::NOT_TERMINAL) { ended = true; break; }
        }
        auto isCapture = [&](size_t k) { return k < lost.size() && lost[k] != ' ' && lost[k] != 0; };
        // The opponent takes on its first or second reply (index 1 or 3), the mover was not
        // already that far down before it, and the material is still down once the exchanges
        // that follow are over (at the first quiet move), so an even trade never counts.
        for (size_t k = 1; k <= 3 && k < deficit.size(); k += 2) {
            if (deficit[k] < kSacrificePoints || deficit[k - 1] >= kSacrificePoints) continue;
            // a capture on the second reply only counts if it takes the piece this move offered
            // (otherwise it's the next move's sacrifice)
            if (k == 3 && (squareOf(in.line[3]) != squareOf(in.playedUci) ||
                           in.line[2].substr(0, 2) == squareOf(in.playedUci))) break;
            size_t j = k + 1;
            while (j < deficit.size() && isCapture(j)) ++j;
            bool known = j < deficit.size();          // a quiet move ends the exchanges inside the line
            int settled = deficit[j - 1];
            // the mover's next move doesn't win it straight back, and it's still down when the dust settles
            bool nextHolds = k + 1 >= deficit.size() || deficit[k + 1] >= kSacrificePoints;
            bool holds = nextHolds && settled >= kSacrificePoints && (known || ended);
            if (holds) {
                sacPoints = deficit[k];
                sacPiece = lost[k];
            }
            break;   // only the first material swing belongs to this move
        }
    }
    if (sacPoints < kSacrificePoints && pieceValue(moved) >= kSacrificePoints) {
        // Offered but not taken: the moved piece hangs and the engine's reply leaves it.
        thc::ChessRules r = cr;
        r.PlayMove(mv);
        std::string to = squareOf(in.playedUci);
        bool replyTakes = in.line.size() >= 2 && squareOf(in.line[1]) == to;
        int gain = bestCaptureGain(r, to);
        if (!replyTakes && gain >= kSacrificePoints) {
            sacPoints = gain;
            sacPiece = moved;
        }
    }

    // ---------------- brilliant
    const Score &after = in.isBest ? in.best : in.played;
    bool forcesMate = after.is_mate && (white ? after.value > 0 : after.value < 0);
    if (sacPoints >= kSacrificePoints && loss <= kBrilliantMaxLossCp && playedCp >= kBrilliantMinAfterCp &&
        (bestCp < kAlreadyWinningCp || onlyMove || forcesMate)) {
        res.kind = Special::Brilliant;
        res.why = std::string("sacrifices ") + pieceName(sacPiece) + " (" + std::to_string(sacPoints) +
                  (sacPoints == 1 ? " point" : " points") + " down)" + (forcesMate ? " and forces mate" : " and stays " + pawns(playedCp));
        return res;
    }

    // ---------------- great
    if (!in.isBest || !onlyMove)
        return res;
    bool keeps = playedCp >= kGreatKeepCp;
    bool saves = secondCp <= kGreatSavesFromCp && playedCp >= kGreatSavedToCp;
    if (!keeps && !saves)
        return res;
    if (secondCp >= kGreatStillWinningCp)
        return res;   // the next best move still wins comfortably: not critical
    if (in.obvious)
        return res;   // a quick look already finds it: not hard to see
    {
        int pieces = 0;
        for (int i = 0; i < 64; ++i) {
            char p = cr.squares[i];
            if (p != ' ' && p != 0 && std::toupper((unsigned char)p) != 'P' && std::toupper((unsigned char)p) != 'K')
                pieces += pieceValue(p);
        }
        if (pieces <= kEndgamePieces) {
            auto result = [](int cp) { return cp >= kResultCp ? 1 : cp <= -kResultCp ? -1 : 0; };
            if (result(playedCp) <= result(secondCp))
                return res;   // endgame: the next best gets the same result, so nothing was decided
        }
    }
    {
        thc::ChessRules after = cr;
        after.PlayMove(mv);
        thc::TERMINAL t = thc::NOT_TERMINAL;
        after.Evaluate(t);
        if (t == thc::TERMINAL_WCHECKMATE || t == thc::TERMINAL_BCHECKMATE)
            return res;   // giving mate is its own reward
    }
    if (in.prevWasCapture && squareOf(in.prevMoveUci) == squareOf(in.playedUci))
        return res;   // just taking back
    if (in.followsUp)
        return res;   // the next step of a combination that was already marked
    {
        char target = pieceAt(cr, squareOf(in.playedUci));
        if (target != ' ' && target != 0) {
            thc::ChessRules after = cr;
            after.PlayMove(mv);
            thc::MOVELIST back;
            after.GenLegalMoveList(&back);
            bool defended = false;
            for (int j = 0; j < back.count; ++j)
                if (squareOf(back.moves[j].TerseOut()) == squareOf(in.playedUci)) { defended = true; break; }
            if (!defended || pieceValue(target) >= pieceValue(moved))
                return res;   // taking free (or at least equal) material is the obvious move
        }
    }
    {
        thc::ChessRules c2 = cr;
        bool inCheck = c2.AttackedPiece(white ? c2.wking_square : c2.bking_square);
        if (inCheck && std::toupper((unsigned char)moved) == 'K')
            return res;   // stepping out of check: the choices are few and forced
    }
    thc::MOVELIST list;
    cr.GenLegalMoveList(&list);
    if (list.count < 3)
        return res;   // (almost) forced
    res.kind = Special::Great;
    res.why = std::string("the only good move: ") + (keeps ? "keeps " + pawns(playedCp) : "saves the game (" + pawns(playedCp) + ")") +
              ", the next best is " + pawns(secondCp);
    return res;
}

} // namespace wolf
