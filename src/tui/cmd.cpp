#include "cmd.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "helpblocks.hpp"
#include "log.hpp"
#include "query.hpp"
#include "state.hpp"
#include "tui/parse_select.hpp"
#include "tui_assert.hpp"
#include "utility/cleanup.hpp"
#include "version.hpp"
#include "widgets.hpp"

namespace g_db = tui_state::db;
namespace g_ui = tui_state::ui;

using CmdResult = std::pair<bool, std::string>;
struct Cmd {
  std::span<const std::string_view> names;
  std::string_view usageArgs;
  std::span<const std::string_view> desc;
  CmdResult (*cmd) (std::string_view);
};


// --- HELPERS --- //

static std::pair<std::string_view, std::string_view> cmd_split_first (
    std::string_view s, char c
)
{
  // trim leading whitespace
  while (!s.empty() && s.front() == ' ') {
    s.remove_prefix (1);
  }
  auto pos = s.find (c);
  if (pos == std::string_view::npos) {
    // trim any trailing whitespace on final token only
    while (!s.empty() && s.back() == ' ') {
      s.remove_suffix (1);
    }
    return {s, {}};  // no c
  }
  return {s.substr (0, pos), s.substr (pos + 1)};
}

static std::vector<std::string_view> cmd_split (std::string_view s, char c)
{
  std::vector<std::string_view> out;
  auto [tok, rest] = cmd_split_first (s, c);
  while (!tok.empty()) {
    out.push_back (tok);
    const auto tmp = cmd_split_first (rest, c);
    tok = tmp.first;
    rest = tmp.second;
  }
  return out;
}

static auto cmd_split_space (std::string_view s)
{
  return cmd_split (s, ' ');
}

// does s contain test
static std::optional<size_t> cmd_find_substr (
    std::string_view s, std::string_view test
)
{
  const auto* it = std::search (
      s.begin(), s.end(), test.begin(), test.end(),
      [] (unsigned char a, unsigned char b) {
        return std::tolower (a) == std::tolower (b);
      }
  );
  if (it == s.end()) {
    return std::nullopt;
  }
  return static_cast<size_t> (it - s.begin());
}

#define CMD_FMT_MISUSE(msg, cmd)                                        \
  fmt::format (                                                         \
      "Misuse - {}. Usage: {} {}", msg, (cmd).names[0], (cmd).usageArgs \
  )

#define CMD_FMT_FAIL(msg) fmt::format ("Failed - {}", msg)

#define CMD_ARGS_EMPTY_OR_FAIL(args, cmd)                       \
  do {                                                          \
    if (!(args).empty()) {                                      \
      return {false, CMD_FMT_MISUSE ("expected no args", cmd)}; \
    }                                                           \
  } while (false)

#define CMD_CLEAN_SQL(sql_sv, cmd)                        \
  do {                                                    \
    while (!(sql_sv).empty() && (sql_sv).back() == ';') { \
      (sql_sv).remove_suffix (1);                         \
    }                                                     \
  } while (false)

#define CMD_GENERIC_SUCCESS "OK!"

static constexpr std::span<const Cmd* const> get_cmd_registry();
std::vector<std::string> build_cmd_ref_table()
{
  constexpr std::string_view headerIndent = "  ";
  constexpr std::string_view bodyIndent = "    ";

  std::vector<std::string> lines{" COMMAND REFERENCE"};
  const auto reg = get_cmd_registry();
  for (const auto* cmd : reg) {
    lines.emplace_back (
        fmt::format (
            "{}`{} {}`:", headerIndent, cmd->names[0], cmd->usageArgs
        )
    );
    for (const auto descLine : cmd->desc) {
      lines.emplace_back (fmt::format ("{}{}", bodyIndent, descLine));
    }
    if (cmd->names.size() > 1) {
      lines.emplace_back (
          fmt::format (
              "{} aliases: {}", bodyIndent,
              fmt::join (cmd->names.subspan (1), ", ")
          )
      );
    }
    if (cmd != reg.back()) {
      lines.push_back ("");
    }
  }
  return lines;
}

// reports only the extended errcode to avoid giving misleading
// error messages due to internal manipulation of user sql in
// `set_query`. FIXME: it's probably possible to do better...
#define CMD_TRY_APPLY_QUERY(query, incomingSql, successMsg)         \
  do {                                                              \
    if (const auto rc = g_db::set_query (query); rc != SQLITE_OK) { \
      std::string failReason =                                      \
          sqlite3_errstr (sqlite3_extended_errcode (g_db::conn));   \
      if (!(incomingSql).empty()) {                                 \
        failReason.append (fmt::format (" - {}", incomingSql));     \
      }                                                             \
      return {false, CMD_FMT_FAIL (failReason)};                    \
    }                                                               \
    return {true, successMsg};                                      \
  } while (false)

// --- COMMANDS --- //
// NOTE: names[0] is the canonical name, the rest are aliases
// NOTE: usage text roughly follows docopt

static constexpr auto quitNames =
    std::to_array<std::string_view> ({"quit", "q", "exit", "close"});
static constexpr auto quitDesc =
    std::to_array<std::string_view> ({"Exit apb."});
static constexpr Cmd quitCmd{
    quitNames, "", quitDesc, [] (std::string_view args) -> CmdResult {
      CMD_ARGS_EMPTY_OR_FAIL (args, quitCmd);
      tui_state::run = false;
      return {true, CMD_GENERIC_SUCCESS};
    }
};

static constexpr auto colNames = std::to_array<std::string_view> ({"col"});
static constexpr auto colDesc = std::to_array<std::string_view> ({
    "Show/hide read data columns in the",
    "table pane. For a list of available",
    "columns, check the manual or run `? select`.",
});
static constexpr Cmd colCmd{
    colNames, "<field-name>...", colDesc,
    // TODO: add tests
    // FIXME: oh for a ctx pointer
    [] (std::string_view args) -> CmdResult {
      // Names of columns in tui_records as written in the schema.
      // Statically allocated on first call to cmd.
      static std::vector<std::string> schemaColNames = []() {
        std::vector<std::string> out;
        sqlite3_stmt* o_stmtSchemaNames = nullptr;
        Defer cleanup_stmtSchemaNames ([&o_stmtSchemaNames]() {
          sqlite3_finalize (o_stmtSchemaNames);
        });
        TUI_S3_EXPECT (
            sqlite3_prepare_v2 (
                g_db::conn,
                R"sql(SELECT name FROM pragma_table_info ('tui_records'))sql",
                -1, &o_stmtSchemaNames, NULL
            ),
            SQLITE_OK
        );
        TUI_S3_EXPECT (sqlite3_step (o_stmtSchemaNames), SQLITE_ROW);
        const auto nCol = sqlite3_column_count (o_stmtSchemaNames);
        TUI_ASSERT (nCol > 0);
        for (int i = 0; i < nCol; i++) {
          schemaColNames.emplace_back (
              reinterpret_cast<const char*> (
                  sqlite3_column_text (o_stmtSchemaNames, i)
              ),
              sqlite3_column_bytes (o_stmtSchemaNames, i)
          );
        }
        return out;
      }();

      CMD_CLEAN_SQL (args, selectCmd);

      if (args == "*") {
        return {
            false, CMD_FMT_MISUSE (
                       "glob selection of columns is not allowed", colCmd
                   )
        };
      }

      auto curSelTerms = g_db::userQuery.select;
      if (args.empty()) {
        curSelTerms.clear();
      }
      else {
        // NOTE: apb disables double quotes faling back to string literal via compile time sqlite options.
        // NOTE: sqlite identifiers are case-insensitive... but sqlite
        // returns them as cased from column_name.
        // NOTE: queries prefixed with the table name like `r.a` are named `a` by sqlite3_column_name.
        // I do not expect users to prefix column names hence I am not checking, and unless they did
        // tui_records.a (the internal unadvertised table name) it would break anyway on attempting to prepare, so...

        std::string sqlCheckSelectNames =
            fmt::format ("SELECT {} FROM tui_records LIMIT 0;", args);
        sqlite3_stmt* o_stmtNameCheck = nullptr;
        Defer cleanup ([&o_stmtNameCheck]() {
          sqlite3_finalize (o_stmtNameCheck);
        });
        const char* sqlTail = nullptr;
        // FIXME: g_ -> t_
        if (const auto rc = sqlite3_prepare_v2 (
                g_db::conn, sqlCheckSelectNames.c_str(), -1,
                &o_stmtNameCheck, &sqlTail
            );
            rc != SQLITE_OK) {
          return {false, CMD_FMT_FAIL (sqlite3_errmsg (g_db::conn))};
        }
        const auto nCol = sqlite3_column_count (o_stmtNameCheck);
        TUI_ASSERT (nCol > 0);

        std::remove_reference_t<decltype (*apb_lex_select (args))> selToks;
        if (const auto ret = apb_lex_select (args); !ret) {
          return {false, CMD_FMT_FAIL (to_string (ret.error()))};
        }
        else {
          selToks = *ret;
        }
        // TODO: maybe not the following in release builds? Fail gracefully.
        TUI_ASSERT (nCol == selToks.size(), nCol, selToks.size(), args);

        std::vector<apb_sel_term_t> newSelTerms;
        newSelTerms.reserve (nCol);
        for (size_t i = 0; i < nCol; i++) {
          const auto& iLexeme = selToks[i];
          const std::string_view iSqliteIdent{
              sqlite3_column_name (o_stmtNameCheck, static_cast<int> (i)),
              static_cast<size_t> (sqlite3_column_bytes (
                  o_stmtNameCheck, static_cast<int> (i)
              ))
          };
          bool iTokIsIdentifier = false;

          // Check latest term i does not shadow an identifier
          // used by any of the previously processed terms:
          for (size_t j = 0; j < i; j++) {
            if (newSelTerms[j].identifier == iSqliteIdent) {
              // identifier is duplicate
              return {
                  false,
                  CMD_FMT_MISUSE (
                      fmt::format (
                          "identifier \"{}\" is repeated", iSqliteIdent
                      ),
                      colCmd
                  )
              };
            }
          }

          // unquote the token if quoted, else do nothing:
          // NOTE: this is busted for the form
          // "expr" "my alias". However, in that case
          // iUnquotedTok still will not match iSqliteIdent.
          // Therefore it doesn't matter when interpreting
          // the token.
          // TODO: verify the above.
          std::string_view iUnquotedTok = iLexeme;
          if (const auto& firstCh = iUnquotedTok.front();
              ((firstCh == '"' || firstCh == '`') &&
               firstCh == iUnquotedTok.back()) ||
              (firstCh == '[' && iUnquotedTok.back() == ']')) {
            iUnquotedTok.remove_prefix (1);
            iUnquotedTok.remove_suffix (1);
          }
          // interpret meaning of i token:
          if (iUnquotedTok.size() == iSqliteIdent.size() &&
              sqlite3_strnicmp (
                  iUnquotedTok.data(), iSqliteIdent.data(),
                  static_cast<int> (iUnquotedTok.size())
              ) == 0) {
            iTokIsIdentifier = true;
            // since we have already prepared the select terms against the
            // records table, the above can only be true if the token
            // is a valid identifier of a column in tui_records:
            TUI_ASSERT (
                std::find (
                    begin (schemaColNames), end (schemaColNames),
                    iUnquotedTok
                ) != end (schemaColNames),
                iUnquotedTok
            );
          }
          else {
            // token must be an expression, and does not refer
            // to column defined in the schema.
            // Check the identifier does not shadow a table col
            // (which sqlite allows):
            if (const auto it = std::find (
                    begin (schemaColNames), end (schemaColNames),
                    iSqliteIdent
                );
                it != end (schemaColNames)) {
              // alias shadows a column name
              return {
                  false,
                  CMD_FMT_MISUSE (
                      fmt::format (
                          "alias {} shadows a pre-existing table column",
                          iSqliteIdent
                      ),
                      colCmd
                  )
              };
            }
          }
          // alias validated:
          newSelTerms.emplace_back (
              std::string{iLexeme}, std::string{iSqliteIdent},
              iTokIsIdentifier
          );
        }

        // TODO/FIXME: could check for illegal tokens (e.g. displaying blobs in table view),
        // though it's really up to the user if they want to mess up the display.

        /* toggle tokens against existing column requests */
        for (size_t i = 0; i < curSelTerms.size();) {
          const auto& curT = curSelTerms[i];
          bool curTErased = false;
          for (size_t j = 0; j < newSelTerms.size(); j++) {
            const auto& newT = newSelTerms[j];
            if (newT.identifier == curT.identifier) {
              // the older term is being superceded.
              curSelTerms.erase (begin (curSelTerms) + i);
              curTErased = true;
              if (newT.tokIsIdentifier) {
                // referring to a previously selected column by the
                // given name, indicating a request to toggle the
                // column off. Therefore the term should not
                // appear at all in the final terms.
                newSelTerms.erase (begin (newSelTerms) + j);
              }
              // else reassigning the name to a new column,
              // and the new term should appear in the final
              // terms (but not the older term).
              // must break after erasing or j-loop will be busted.
              break;
            }
          }
          // if curT has been erased, elements will have moved down by one,
          // and the next element is available at i without incrementing.
          if (curTErased) {
            continue;
          }
          i++;
        }
        // in display, pre-existing columns should come first in the ordering,
        // new columns should be added to the right:
        curSelTerms.append_range (newSelTerms);
      }


      // RECAP: I was implementing the aggregate query which would retrieve
      // widths for columns user is requesting to display. In doing so I realised
      // I would need to gain more perspective on how the column command
      // was going to work, and how it was going to pass data to `set_query`, to
      // fully know where it was best to make that width query.
      // I have attempted to translate my intention into current `col` command
      // implementation here, but it is untested/unverified, and needs a look
      // over first to ensure completeness also.
      // The correct place to retrieve widths is within set_query, as
      // it is at that point that arbitrary user-generated columns have had
      // their results caluclated.

      // OLD RECAP:
      // Now for each token, if it has an alias, we want to materialise on
      // the temp table so the custom field can be referred to by name in
      // WHERE/ORDER BY.
      // Otherwise we can just add to select statement unaltered.
      // Select statement will always start with mandatory columns.
      // Any columns in statement after that point we will try to display
      // as a column with col_to_string
      // TODO!

      CMD_TRY_APPLY_QUERY (curSelTerms, args, CMD_GENERIC_SUCCESS);
    }
};

static constexpr auto whereNames =
    std::to_array<std::string_view> ({"where", "w", "wh", "WHERE"});
static constexpr auto whereDesc = std::to_array<std::string_view> ({
    "Start a new WHERE clause, overwriting",
    "any existing condition. Omitting the",
    "[condition] argument will clear the current",
    "WHERE clause. For a reference of queryable",
    "columns, check the manual or run `? col`.",
});
static constexpr Cmd whereCmd{
    whereNames, "[condition]", whereDesc,
    [] (std::string_view args) -> CmdResult {
      CMD_CLEAN_SQL (args, whereCmd);
      // copy in case sql compile fails
      auto query = g_db::userQuery;
      query.where.clear();

      if (!args.empty()) {
        constexpr std::string_view orderBy{" ORDER BY "};
        if (const auto pos = cmd_find_substr (args, orderBy); pos) {
          query.where = args.substr (0, *pos);
          query.orderBy = args.substr (*pos + orderBy.size());
        }
        else {
          query.where = args;
        }
      }

      CMD_TRY_APPLY_QUERY (query, args, CMD_GENERIC_SUCCESS);
    }
};

static constexpr auto orderNames = std::to_array<std::string_view> (
    {"order by", "o", "order", "ORDER BY", "sort"}
);
static constexpr auto orderDesc = std::to_array<std::string_view> ({
    "Sort reads by ORDER BY expression. Clears order",
    "by with no args, resetting to default ordering.",
    "When viewing multiple alignments, reads are",
    "always sorted by file as the primary key.",
});
static constexpr Cmd orderCmd{
    orderNames, "[condition]", orderDesc,
    [] (std::string_view args) -> CmdResult {
      CMD_CLEAN_SQL (args, orderCmd);
      auto query = g_db::userQuery;
      query.orderBy = args;

      CMD_TRY_APPLY_QUERY (query, args, CMD_GENERIC_SUCCESS);
    }
};

static constexpr auto countNames =
    std::to_array<std::string_view> ({"count", "ct"});
static constexpr auto countDesc = std::to_array<std::string_view> ({
    "Count reads matching <condition>, AND-concatenated",
    "onto the current WHERE clause if present.",
});
static constexpr Cmd countCmd{
    countNames, "<condition>", countDesc,
    [] (std::string_view args) -> CmdResult {
      CMD_CLEAN_SQL (args, countCmd);
      if (args.empty()) {
        return {false, CMD_FMT_MISUSE ("no condition given", countCmd)};
      }
      auto query = g_db::userQuery;
      const auto curWhere = query.where;

      std::string sqlCountQuery{"SELECT COUNT(*) FROM tui_records WHERE "};
      if (!curWhere.empty()) {
        sqlCountQuery.append (
            fmt::format ("({}) AND ({});", curWhere, args)
        );
      }
      else {
        sqlCountQuery.append (fmt::format ("{};", args));
      }

      // only the new args can be at fault; the rest already compiled
      const auto fail_with_args = [&args]() {
        std::string reason = sqlite3_errmsg (g_db::conn);
        if (!args.empty()) {
          reason = fmt::format ("{} - {}", reason, args);
        }
        return CMD_FMT_FAIL (reason);
      };

      sqlite3_stmt* o_stmt = nullptr;
      if (sqlite3_prepare_v2 (
              g_db::conn, sqlCountQuery.data(), -1, &o_stmt, NULL
          ) != SQLITE_OK) {
        return {false, fail_with_args()};
      }
      Defer stmt_cleanup ([&]() { sqlite3_finalize (o_stmt); });

      if (const int rc = sqlite3_step (o_stmt); rc != SQLITE_ROW) {
        return {false, fail_with_args()};
      }

      auto msg = std::string{args};
      if (curWhere.empty()) {
        msg.append (": ");
      }
      else {
        msg.append (fmt::format (" / {}: ", curWhere));
      }
      msg.append (
          fmt::format (
              "{}/{} reads", sqlite3_column_int64 (o_stmt, 0),
              g_db::nQueryRows
          )
      );
      return {true, msg};
    }
};

static constexpr auto countAllNames =
    std::to_array<std::string_view> ({"count all", "cta"});
static constexpr auto countAllDesc = std::to_array<std::string_view> (
    {"Count all reads matching <condition>"}
);
static constexpr Cmd countAllCmd{
    countAllNames, "<condition>", countAllDesc,
    [] (std::string_view args) -> CmdResult {
      CMD_CLEAN_SQL (args, countAllCmd);
      if (args.empty()) {
        return {false, CMD_FMT_MISUSE ("no condition given", countAllCmd)};
      }

      std::string sqlCountQuery = fmt::format (
          "SELECT COUNT(*) FROM tui_records WHERE {}\n;", args
      );

      // only the new args can be at fault; the rest already compiled
      const auto fail_with_args = [&args]() {
        std::string reason = sqlite3_errmsg (g_db::conn);
        if (!args.empty()) {
          reason = fmt::format ("{} - {}", reason, args);
        }
        return CMD_FMT_FAIL (reason);
      };

      sqlite3_stmt* o_stmt = nullptr;
      if (sqlite3_prepare_v2 (
              g_db::conn, sqlCountQuery.data(), -1, &o_stmt, NULL
          ) != SQLITE_OK) {
        return {false, fail_with_args()};
      }
      Defer stmt_cleanup ([&]() { sqlite3_finalize (o_stmt); });

      if (const int rc = sqlite3_step (o_stmt); rc != SQLITE_ROW) {
        return {false, fail_with_args()};
      }

      return {
          true, fmt::format (
                    "{}: {}/{} reads", args,
                    sqlite3_column_int64 (o_stmt, 0), g_db::dbTotalRows
                )
      };
    }
};

static constexpr auto clearNames =
    std::to_array<std::string_view> ({"clear", "cl"});
static constexpr auto clearDesc = std::to_array<std::string_view> ({
    "Clear current query, resetting",
    "both WHERE and ORDER BY.",
});
static constexpr Cmd clearCmd{
    clearNames, "", clearDesc, [] (std::string_view args) -> CmdResult {
      if (!args.empty()) {
        return {false, CMD_FMT_MISUSE ("expected no args", clearCmd)};
      }

      auto query = g_db::userQuery;
      query.where.clear();
      query.orderBy.clear();

      CMD_TRY_APPLY_QUERY (query, args, "Reset query");
    }
};

std::expected<bool*, std::string> find_toggle (std::string_view name)
{
  // US spelling
  if (name == "color") {
    name = "colour";
  }
  static constexpr std::array<std::pair<std::string_view, bool*>, 8>
      toggles{{
          {"quality", &g_ui::drawQualTrack},
          {"insertion", &g_ui::drawInsTrack},
          {"anchor", &g_ui::drawAnchor},
          {"table", &g_ui::drawTable},
          {"sparkline", &g_ui::drawSparkline},
          {"clips", &g_ui::drawClips},
          {"mask", &g_ui::drawMask},
          {"colour", &g_ui::drawColour},
      }};
  // reject ambiguous prefixes, e.g. `c`
  std::vector<std::string_view> matches;
  bool* toggle = nullptr;
  for (const auto& [option, flag] : toggles) {
    if (option.starts_with (name)) {
      matches.push_back (option);
      toggle = flag;
    }
  }
  if (matches.empty()) {
    return std::unexpected (fmt::format ("Unknown option: \"{}\"", name));
  }
  if (matches.size() > 1) {
    return std::unexpected (
        fmt::format (
            "Ambiguous option: \"{}\" ({})", name,
            fmt::join (matches, ", ")
        )
    );
  }
  return toggle;
}

static constexpr auto toggleNames =
    std::to_array<std::string_view> ({"toggle", "tg"});
static constexpr auto toggleDesc = std::to_array<std::string_view> ({
    "Toggle various aspects of the display.",
    "- quality:   read quality track in",
    "             alignment pane.",
    "- insertion: read insertion track in",
    "             alignment pane.",
    "- anchor:    ring over the base before",
    "             each insertion.",
    "- table:     table pane.",
    "- sparkline: switch quality track",
    "             between Phred ASCII and a",
    "             quick-look sparkline graph.",
    "- clips:     soft clips as bases, e.g.",
    "             (ACGT), or as lengths, s(4).",
    "- mask:      `=` for bases matching the",
    "             reference. Off shows the",
    "             bases, mismatches highlighted.",
    "- colour:    colour the reference and read",
    "             bases not matching it. Also",
    "             `color`.",
    "`toggle` accepts any unambiguous prefix",
    "of the argument, e.g. `tg qual`.",
});
static constexpr Cmd toggleCmd{
    toggleNames, "<option>", toggleDesc,
    [] (std::string_view args) -> CmdResult {
      const auto tokens = cmd_split_space (args);
      if (tokens.size() != 1) {
        return {
            false, CMD_FMT_MISUSE ("takes a single argument", toggleCmd)
        };
      }
      const auto found = find_toggle (tokens.back());
      if (!found) {
        return {false, CMD_FMT_MISUSE (found.error(), toggleCmd)};
      }
      bool& toggle = **found;
      if (&toggle == &g_ui::drawMask && !g_db::locusInfo.refSlice) {
        // true to clear input; nothing to retry
        return {true, "No reference loaded, no effect"};
      }
      toggle = !toggle;
      return {true, CMD_GENERIC_SUCCESS};
    }
};

enum HelpTopic : uint8_t { topicNav, topicCmd, topicCol, topicCount };
static constexpr std::array<std::string_view, HelpTopic::topicCount>
    helpTopicNames{{
        [HelpTopic::topicNav] = "nav",
        [HelpTopic::topicCmd] = "cmd",
        [HelpTopic::topicCol] = "col",
    }};

static constexpr auto helpNames =
    std::to_array<std::string_view> ({"help", "h", "?"});
static constexpr auto helpDesc = std::to_array<std::string_view> ({
    "Show help for given topic,",
    "or general help with no args.",
});
static constexpr Cmd helpCmd{
    helpNames, "[(nav|cmd|col)]", helpDesc,
    [] (std::string_view args) -> CmdResult {
      const auto tokens = cmd_split_space (args);
      if (tokens.size() > 1) {
        return {false, CMD_FMT_MISUSE ("too many args", helpCmd)};
      }

      helpblocks::TextBlockRef content;
      if (tokens.empty()) {
        static std::vector<std::string> appBlock;
        static std::vector<std::string_view> appBlockView;
        appBlock.assign (helpblocks::app.begin(), helpblocks::app.end());
        appBlock.push_back ("");
        appBlock.push_back (fmt::format (" apb version {}", APB_VERSION));
        appBlockView.assign (appBlock.begin(), appBlock.end());
        content = appBlockView;
      }
      else if (std::ranges::contains (helpTopicNames, tokens[0])) {
        const auto topic = tokens[0];
        if (topic == helpTopicNames[HelpTopic::topicNav]) {
          content = helpblocks::navigation;
        }
        else if (topic == helpTopicNames[HelpTopic::topicCmd]) {
          static std::vector<std::string> cmdBlock;
          static std::vector<std::string_view> cmdBlockView;
          cmdBlock = build_cmd_ref_table();
          cmdBlockView.assign (cmdBlock.begin(), cmdBlock.end());
          content = cmdBlockView;
        }
        else if (topic == helpTopicNames[HelpTopic::topicCol]) {
          content = helpblocks::tableColumns;
        }
        else {
          TUI_UNREACHABLE ("unrecognised help topic");
        }
      }
      else {
        return {
            false, CMD_FMT_MISUSE (
                       fmt::format ("unknown topic {}", tokens[0]), helpCmd
                   )
        };
      }

      if (!size_and_set_overlay_widget (content)) {
        return {
            false, CMD_FMT_FAIL ("terminal too small to display help pane")
        };
      }
      apb_log::log_push ("focusing overlay");
      tui_state::focus = tui_state::focus_mode_t::overlayMode;
      return {true, CMD_GENERIC_SUCCESS};
    }
};


static constexpr std::span<const Cmd* const> get_cmd_registry()
{
  static constexpr auto registry = std::to_array<const Cmd*> ({
      /* all cmds must be added here */
      &helpCmd,
      &quitCmd,
      &whereCmd,
      &orderCmd,
      &countCmd,
      &countAllCmd,
      &clearCmd,
      &colCmd,
      &toggleCmd,
  });
  return registry;
}

// get vector of pairs of all command names/aliases
// in length order, for safe prefix matching by
// longest first
static auto get_cmd_name_map()
{
  static const auto nameMap = []() {
    std::vector<std::pair<std::string_view, const Cmd*>> nameArr;
    for (const auto* cmd : get_cmd_registry()) {
      for (const auto& name : cmd->names) {
        nameArr.emplace_back (name, cmd);
      }
    }
    std::sort (
        begin (nameArr), end (nameArr), [] (const auto& a, const auto& b) {
          return a.first.size() > b.first.size();
        }
    );
    return nameArr;
  }();
  return nameMap;
}

std::pair<ExecStatus, std::string> exec_cmd (std::string_view call)
{
  for (const auto& [name, cmd] : get_cmd_name_map()) {
    if (call == name) {
      const auto res = cmd->cmd ("");
      if (res.first) {
        return {ExecStatus::success, res.second};
      }
      return {ExecStatus::fail, res.second};
    }
    if (call.starts_with (std::string{name} + " ")) {
      auto args = call.substr (name.size() + 1);
      // trim leading and trailing whitespace
      // NOTE: input does not accept tabs, only space
      while (!args.empty() && args.front() == ' ') {
        args.remove_prefix (1);
      }
      while (!args.empty() && args.back() == ' ') {
        args.remove_suffix (1);
      }
      const auto res = cmd->cmd (args);
      if (res.first) {
        return {ExecStatus::success, res.second};
      }
      return {ExecStatus::fail, res.second};
    }
  }
  return {ExecStatus::unknown, fmt::format ("Unknown command: {}", call)};
}

#ifndef DOCTEST_CONFIG_DISABLE

#include "doctest.h"

TEST_CASE ("command registry has no overlapping names")
{
  std::vector<std::string_view> names;
  for (const auto* cmd : get_cmd_registry()) {
    names.insert (names.end(), cmd->names.begin(), cmd->names.end());
  }
  std::ranges::sort (names);
  const auto dup = std::ranges::adjacent_find (names);
  if (dup != names.end()) {
    FAIL ("duplicate command name: ", *dup);
  }
}

TEST_CASE ("find_toggle matches option prefixes, as the toggle command")
{
  CHECK (find_toggle ("colour") == &g_ui::drawColour);
  CHECK (find_toggle ("color") == &g_ui::drawColour);
  CHECK (find_toggle ("qual") == &g_ui::drawQualTrack);
  CHECK_FALSE (find_toggle ("c"));  // clips, colour
  CHECK_FALSE (find_toggle ("Colour"));
  CHECK_FALSE (find_toggle ("bogus"));
}

TEST_CASE ("command descriptions are <= 50 characters in width")
{
  for (const auto* cmd : get_cmd_registry()) {
    for (const auto& line : cmd->desc) {
      if (line.size() > 50) {
        FAIL (
            fmt::format (
                "{}: command has description line exceeding 50 "
                "characters:\n{}",
                cmd->names[0], line
            )
        );
      }
    }
  }
}

#endif  // DOCTEST_CONFIG_DISABLE
