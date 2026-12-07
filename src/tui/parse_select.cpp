#include "parse_select.hpp"

#include <cstddef>
#include <optional>
#include <regex>
#include <string_view>

#include "utility/debug.hpp"
#include "utility/stringify.hpp"

namespace {

enum sql_fsm_state_t : uint8_t {
  normal,
  // These are the three ways
  // you can "quote" a
  // column identifier
  // in sqlite as compiled by apb.
  inDoubleQuotes,
  inBackticks,
  inSquares,
  // single quotes always refer to string literals
  inSingleQuotes,
};

}  // namespace

std::string to_string (const apb_lex_status_t& err)
{
  using enum apb_lex_status_t::code_t;

  if (err.code == success) {
    return "success";
  }
  std::string msg = "Error in select clause";
  if (!err.tail.empty()) {
    msg += " at '";
    msg += std::string_view{
        begin (err.tail), std::min (err.tail.size(), 5UL)
    };
    if (err.tail.size() > 5) {
      msg += "...";
    }
    msg += "': ";
  }
  else {
    msg += ": ";
  }
  switch (err.code) {
  case comment:
    msg += "comment in clause";
    break;
  case imbalancedParens:
    msg += "imbalanced parentheses";
    break;
  case imbalancedQuotes:
    msg += "imbalanced quotes";
    break;
  case unexpectedEoS:
    msg += "unexpected end of clause";
    break;
  case illegalChar:
    msg += "illegal character";
    break;
  case emptyTok:
    msg += "empty token";
    break;
  case emptyIdentifierTok:
    msg += "empty quoted identifier";
  case globChar:
    msg += "glob tokens are not allowed";
    break;
  case statementTerminated:
    msg += "unexpected terminating semi-colon";
    break;
  case unterminatedParens:
    msg += "statement ended within unterminated parentheses";
    break;
  case unterminatedQuotes:
    msg += "statement ended within unterminated quotes";
    break;
  case success:
    // TUI_UNREACHABLE("success state should already have been handled");
  }
  return msg;
}

// SOURCES: sqlite3 select statement and language docs (for quoting)
// and tokenizer.c
// TODO: write up spec
// returns number of valid lexemes written to `lexemesOut`
apb_lex_status_t apb_lex_select (
    std::string_view apbSelect, std::span<std::string_view> lexemesOut
)
{
  using enum apb_lex_status_t::code_t;

  if (apbSelect.empty()) {
    return apb_lex_status_t{success, 0, apbSelect};
  }
  if (lexemesOut.size() < 1) {
    return apb_lex_status_t{success, 0, apbSelect};
  }

  sql_fsm_state_t state = normal;
  int parenDepth = 0;
  size_t curTokStart = 0;
  size_t iChIdx = 0;
  size_t nTokEmitted = 0;
#define EMIT_TOKEN                                                        \
  do {                                                                    \
    std::string_view tok = {                                              \
        begin (apbSelect) + curTokStart, begin (apbSelect) + iChIdx       \
    };                                                                    \
    while (!tok.empty() && tok.front() == ' ') {                          \
      tok.remove_prefix (1);                                              \
    }                                                                     \
    while (!tok.empty() && tok.back() == ' ') {                           \
      tok.remove_suffix (1);                                              \
    }                                                                     \
    if (tok.empty()) {                                                    \
      return {emptyTok, nTokEmitted, apbSelect.substr (curTokStart)};     \
    }                                                                     \
    const auto& firstCh = tok.front();                                    \
    if ((firstCh == tok.back() && (firstCh == '"' || firstCh == '`')) ||  \
        (firstCh == '[' && tok.back() == ']')) {                          \
      return {                                                            \
          emptyIdentifierTok, nTokEmitted, apbSelect.substr (curTokStart) \
      };                                                                  \
    }                                                                     \
    lexemesOut[nTokEmitted] = tok;                                        \
  } while (0)

  while (iChIdx < apbSelect.size() && nTokEmitted < lexemesOut.size()) {
    const auto& ch = apbSelect[iChIdx];
    switch (ch) {
    // shared between modes
    // TODO: control chars?
    case '\0':
      return {illegalChar, nTokEmitted, apbSelect.substr (iChIdx)};
    default:
      break;
    }
    switch (state) {
    case normal:
      switch (ch) {
      case ';':
        return {
            statementTerminated, nTokEmitted, apbSelect.substr (iChIdx)
        };

      // brackets
      // We split only on top-level tokens, i.e.
      // only when depth = 0, hence depth is
      // tracked.
      case '(':
        parenDepth++;
        break;
      case ')':
        parenDepth--;
        if (parenDepth < 0) {
          return {
              imbalancedParens, nTokEmitted, apbSelect.substr (iChIdx)
          };
        }
        break;

      case '`':
        state = inBackticks;
        break;
      case '\'':
        state = inSingleQuotes;
        break;
      case '"':
        state = inDoubleQuotes;
        break;
      case '[':
        state = inSquares;
        break;
      case ']':
        return {imbalancedQuotes, nTokEmitted, apbSelect.substr (iChIdx)};

      // comments
      case '/':
        // Since comments are parse errors, I think we
        // can just ignore closing */. The opening /*
        // should always fail.
        if (iChIdx + 1 >= apbSelect.size()) {
          return {unexpectedEoS, nTokEmitted, {}};
        }
        if (apbSelect[iChIdx + 1] == '*') {
          // comment, error
          return {comment, nTokEmitted, apbSelect.substr (iChIdx)};
        }
        break;
      case '-':
        if (iChIdx + 1 >= apbSelect.size()) {
          return {unexpectedEoS, nTokEmitted, {}};
        }
        if (apbSelect[iChIdx + 1] == '-') {
          return {comment, nTokEmitted, apbSelect.substr (iChIdx)};
        }
        break;

      // glob not preceded by comment char
      case '*':
        return {globChar, nTokEmitted, apbSelect.substr (iChIdx)};

      // comma, for detecting complete top-level tokens
      case ',':
        if (parenDepth == 0) {
          // try push a token onto output
          EMIT_TOKEN;
          nTokEmitted++;
          iChIdx++;
          curTokStart = iChIdx;
          continue;
        }
        break;

      default:
        break;
      }
      break;
    case inSingleQuotes:
      switch (ch) {
      case '\'':
        state = normal;
        break;
      default:
        break;
      }
      break;
    case inDoubleQuotes:
      switch (ch) {
      case '"':
        state = normal;
        break;
      default:
        break;
      }
      break;
    case inBackticks:
      switch (ch) {
      case '`':
        state = normal;
        break;
      default:
        break;
      }
      break;
    case inSquares:
      switch (ch) {
      // sqlite does not have nesting of square brackets
      // A column quoted like [a[b] is named `a[b`
      // So we only check for right square.
      // [a]b] is always invalid SQL in sqlite and is
      // not a valid quoted identifier.
      case ']':
        state = normal;
        break;
      default:
        break;
      }
      break;
    }
    iChIdx++;
  }

  // terminal conditions
  if (state != normal) {
    return {unterminatedQuotes, nTokEmitted, apbSelect.substr (iChIdx)};
  }
  if (parenDepth != 0) {
    CERR_DEBUG ("paren depth is:");
    CERR_DEBUG (std::to_string (parenDepth));
    return {unterminatedParens, nTokEmitted, apbSelect.substr (iChIdx)};
  }

  // collect terminal token
  EMIT_TOKEN;
  nTokEmitted++;

  return apb_lex_status_t{success, nTokEmitted, apbSelect.substr (iChIdx)};
#undef EMIT_TOKEN
}

// NOTE: commented out sections retained while value is
// considered.
// static std::optional<std::string_view> apb_find_alias (
//     std::string_view selectToken
// )
// {
//   APB_ASSERT (selectToken.front() != ' ', selectToken.front());
//   APB_ASSERT (selectToken.back() != ' ', selectToken.back());

//   // A token has a well-formed alias if it matches the following regex:
//   // This took a while to figure out!
//   static const std::regex re (
//       R"re(^(?:(?:(['`"]).*\1|\[.*\])\s*|[^'`" \[].*\s\s*)[aA][sS] *((?:(['"`]).+\3|\[.+\]| [^"'`\[]+))$)re"
//   );

//   std::match_results<std::string_view::const_iterator> m;
//   std::string_view out;
//   if (std::regex_match (begin (selectToken), end (selectToken), m, re)) {
//     // The second capturing group of the regex contains the alias
//     out = {m[2].first, m[2].second};
//   }
//   while (!out.empty() && out.front() == ' ') {
//     out.remove_prefix (1);
//   }
//   if (out.empty()) {
//     return std::nullopt;
//   }
//   return out;
// }


#ifndef DOCTEST_CONFIG_DISABLE

#include "doctest.h"

template <>
struct doctest::StringMaker<std::vector<std::string_view>> {
  static String convert (const std::vector<std::string_view>& toks)
  {
    std::string out = "{";
    for (size_t i = 0; i < toks.size(); i++) {
      if (i != 0) {
        out += ", ";
      }
      out += '"';
      out += toks[i];
      out += '"';
    }
    out += "}";
    return out.c_str();
  }
};

template <>
struct doctest::StringMaker<apb_lex_status_t> {
  static String convert (const apb_lex_status_t& err)
  {
    return to_string (err).c_str();
  }
};

template <>
struct doctest::StringMaker<apb_lex_status_t::code_t> {
  static String convert (const apb_lex_status_t::code_t& code)
  {
    switch (code) {
    case apb_lex_status_t::success:
      return "success";
    case apb_lex_status_t::comment:
      return "comment";
    case apb_lex_status_t::imbalancedParens:
      return "imbalanced parens";
    case apb_lex_status_t::unterminatedParens:
      return "unterminated parens";
    case apb_lex_status_t::imbalancedQuotes:
      return "imbalanced quotes";
    case apb_lex_status_t::unterminatedQuotes:
      return "untermianted quotes";
    case apb_lex_status_t::unexpectedEoS:
      return "unexpected end of string";
    case apb_lex_status_t::statementTerminated:
      return "statement terminated";
    case apb_lex_status_t::illegalChar:
      return "illegal char in statement";
    case apb_lex_status_t::emptyTok:
      return "empty top-level token";
    case apb_lex_status_t::emptyIdentifierTok:
      return "empty identifier token";
    case apb_lex_status_t::globChar:
      return "glob char in clause";
      break;
    }
  }
};

TEST_CASE (NAME_OF (apb_lex_select))
{
#define REQUIRE_TOKS(inStr, ...)                                \
  do {                                                          \
    const auto exp = std::vector<std::string_view> __VA_ARGS__; \
    std::vector<std::string_view> out (exp.size());             \
    const auto ret = apb_lex_select (inStr, out);               \
    REQUIRE (ret.code == apb_lex_status_t::success);            \
    REQUIRE (out == exp);                                       \
  } while (0)

#define REQUIRE_ERR(inStr, type)                  \
  do {                                            \
    std::vector<std::string_view> out (30);       \
    const auto ret = apb_lex_select (inStr, out); \
    REQUIRE (ret.code == apb_lex_status_t::type); \
  } while (0)

  SUBCASE ("tokenisation tests")
  {
    SUBCASE ("unit tokens") { REQUIRE_TOKS ("a,b,c", {"a", "b", "c"}); }
    SUBCASE ("aliased columns")
    {
      REQUIRE_TOKS ("a, b AS foo, c bar", {"a", "b AS foo", "c bar"});
    }
    SUBCASE ("complex tokens")
    {
      REQUIRE_TOKS (
          "a, b > 3, instr(c, 'ACTG') AS foo, substr(d, 1, 10) GLOB "
          "'A[GT]C'",
          {"a", "b > 3", "instr(c, 'ACTG') AS foo",
           "substr(d, 1, 10) GLOB 'A[GT]C'"}
      );
    }
  }

  SUBCASE ("empty input returns empty") { REQUIRE_TOKS ("", {}); }

  SUBCASE ("/* comment is error")
  {
    REQUIRE_ERR ("a,b, /* comment */ c, d", comment);
  }

  SUBCASE ("/* comment inside quotes is ignored")
  {
    REQUIRE_TOKS ("a, 'n/*ame'", {"a", "'n/*ame'"});
  }

  SUBCASE ("-- comment is error")
  {
    REQUIRE_ERR ("a,b, -- comment", comment);
  }

  SUBCASE ("-- comment inside quotes is ignored")
  {
    REQUIRE_TOKS ("a, 'n--ame'", {"a", "'n--ame'"});
  }

  SUBCASE ("imbalanced brackets is error")
  {
    constexpr std::string_view in = "((a,b,c)";
    REQUIRE_ERR (in, unterminatedParens);
  }

  SUBCASE ("imbalanced quotes is error")
  {
    constexpr std::string_view in = "'a,b,c''";
    REQUIRE_ERR (in, unterminatedQuotes);
  }
#undef REQUIRE_TOKS
#undef REQUIRE_ERR
}

template <>
struct doctest::StringMaker<std::nullopt_t> {
  static String convert (const std::nullopt_t&) { return "nullopt"; }
};

template <>
struct doctest::StringMaker<std::optional<std::string_view>> {
  static String convert (const std::optional<std::string_view>& ex)
  {
    return ex ? ex.value().data() : "nullopt";
  }
};

// TEST_CASE (NAME_OF (apb_find_alias))
// {
//   SUBCASE ("empty returns nullopt")
//   {
//     REQUIRE (apb_find_alias ("") == std::nullopt);
//   }

//   SUBCASE ("no AS alias returns nullopt")
//   {
//     REQUIRE (apb_find_alias ("a") == std::nullopt);
//     REQUIRE (apb_find_alias ("colasname") == std::nullopt);
//     REQUIRE (apb_find_alias ("'col AS weird name'") == std::nullopt);
//     REQUIRE (apb_find_alias ("col alias_without_AS") == std::nullopt);
//   }

//   SUBCASE ("malformed alias returns nullopt")
//   {
//     REQUIRE (apb_find_alias ("col AS") == std::nullopt);
//     REQUIRE (apb_find_alias ("[col AS x") == std::nullopt);
//     REQUIRE (apb_find_alias ("'col] AS x") == std::nullopt);
//     REQUIRE (apb_find_alias ("'col AS x") == std::nullopt);
//     REQUIRE (apb_find_alias ("col AS 'x") == std::nullopt);
//     REQUIRE (apb_find_alias ("col AS [x") == std::nullopt);
//   }

//   SUBCASE ("bare alias")
//   {
//     REQUIRE (apb_find_alias ("col AS x") == "x");
//     REQUIRE (apb_find_alias ("col as x") == "x");
//     REQUIRE (apb_find_alias ("col aS x") == "x");
//     REQUIRE (apb_find_alias ("col AS   x") == "x");
//   }

//   SUBCASE ("quoted and bracketed aliases keep delimiters")
//   {
//     REQUIRE (apb_find_alias ("col AS 'x y'") == "'x y'");
//     REQUIRE (apb_find_alias ("col AS \"x y\"") == "\"x y\"");
//     REQUIRE (apb_find_alias ("col AS `x y`") == "`x y`");
//     REQUIRE (apb_find_alias ("col AS [x y]") == "[x y]");
//     REQUIRE (apb_find_alias ("col AS'x'") == "'x'");
//     REQUIRE (apb_find_alias ("col AS[x]") == "[x]");
//   }

//   SUBCASE ("quoted and bracketed columns")
//   {
//     REQUIRE (apb_find_alias ("'col name' AS x") == "x");
//     REQUIRE (apb_find_alias ("\"col name\" AS x") == "x");
//     REQUIRE (apb_find_alias ("`col name` AS x") == "x");
//     REQUIRE (apb_find_alias ("[col name] AS 'x y'") == "'x y'");
//     REQUIRE (apb_find_alias ("'col'AS x") == "x");
//   }

//   SUBCASE ("complex expressions")
//   {
//     REQUIRE (apb_find_alias ("instr(c, 'ACTG') AS foo") == "foo");
//     REQUIRE (apb_find_alias ("count(*) AS n") == "n");
//     REQUIRE (apb_find_alias ("a AS b AS c") == "c");
//   }
// }

#endif
