#pragma once

#include <span>
#include <string>
#include <string_view>

struct apb_lex_status_t {
  enum code_t : uint8_t {
    success,
    comment,
    imbalancedParens,
    unterminatedParens,
    imbalancedQuotes,
    unterminatedQuotes,
    unexpectedEoS,
    statementTerminated,
    illegalChar,
    emptyTok,
    emptyIdentifierTok,
    globChar,
  };
  code_t code = success;
  size_t nTokEmitted = 0;
  std::string_view tail;
};
std::string to_string (const apb_lex_status_t& err);

// Parse an SQL select clause into lexemes in `lexemesOut`. Returns a status
// struct containing a status code, the number of elements filled in lexemesOut,
// and a view of any unprocessed remainder of the input string.
// Lexemes are stripped of trailing and leading whitespace.
// Fills at most lexemesOut.size() elements; check status .code to ensure success.
// On failure to lex input into tokens, .code indcates the error, and .tail is
// a view of the input beginning at the problem.
//
// Expects only a select clause; must not be followed by WHERE, ORDER BY, etc.
// The clause must have no leading or trailing whitespace, or leading SQL keywords
// (e.g. SELECT, DISTINCT), etc.
//
// token validity is up to the caller. Success of the function in parsing
// the input does not imply valid SQL, and some valid SQL is intentionally
// rejected by apb in select clauses. Prepare the statement first to check
// SQL validity (and if necessary size the buffer to be used for `lexemesOut`).
[[nodiscard]] apb_lex_status_t apb_lex_select (
    std::string_view apbSelect, std::span<std::string_view> lexemesOut
);
