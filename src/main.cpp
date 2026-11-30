#include <fmt/format.h>
#include <fmt/std.h>
#include <qrf.h>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "apb_sqlite_ext/apb_ext.h"
#include "tui/cmd.hpp"
#include "tui/ingest.hpp"
#include "tui/log.hpp"
#include "tui/manual.hpp"
#include "tui/run.hpp"
#include "tui/version.hpp"
#include "utility/apb_assert.hpp"
#include "utility/cleanup.hpp"
#include "utility/stringify.hpp"

// max pileup size, to prevent accidentally loading
// some node-destroying pileup.
#define DEPTH_LIMIT 500'000
#define GB_LIMIT 4
#define MAX_ALNS 99

// NOTE: helptext is not constructed from
// CLI definition. Must regularly check they
// have not drifted.
// clang-format off
static constexpr std::string_view cliHelp =
R"txt(usage: apb [options] MODE [mode args...]

 apb is a read searcher and terminal-based genome browser.
 It features an easy-to-navigate interface and powerful
 SQL-based query syntax.

 Print the manual with `apb --manual` for a complete, concise
 guide to using apb. It is best read with a pager, e.g.
 `apb --manual | less`.

 Type `help` and press enter in the TUI for in-app help.

options:
  --manual                Print the apb manual to stdout and exit.
  --log PATH              Log debug info to PATH.
  -h, --help              show this help message and exit.
  -v, --version           print version information and exit.

modes:
  view                    browse reads at a locus in the TUI.
  query                   run an SQL query against reads at a
                          locus, printing results to stdout
                          as CSV.

view:
  usage: apb view [options] LOCUS ALN...
         apb view [options] --demo

  arguments:
    LOCUS     genomic locus, e.g. chr1:12345 (1-based).
    ALN...    alignment file/s (sam/bam/cram).

  options:
    -r, --ref FASTA         reference fasta; TUI will display
                            divergence from reference in reads.
                            Invalid with --demo.
    --no-limit-mem          Remove the default limits of ~)txt" STR(GB_LIMIT) R"txt(Gb max
                            pileup size and )txt" STR(DEPTH_LIMIT) R"txt( reads per file.
                            Invalid with --demo.
    -0, --zero-based        treat the LOCUS argument as 0-based
                            (e.g. from a BED file), instead of
                            1-based, at the CLI.
                            The TUI will still show 1-based
                            coordinates.
                            Invalid with --demo.
    -s, --settings LIST     set display options on opening the
                            TUI, as OPTION=on|off,..., e.g.
                            mask=off,colour=on.
                            See `apb --manual` for a full list
                            of toggle options.
    --demo                  View demo data.

query:
  usage: apb query [options] QUERY LOCUS ALN...
         apb query [options] --demo QUERY
         apb query --schema

  arguments:
    QUERY     SQL query.
    LOCUS     as for view.
    ALN...    as for view.

  options:
    -r, --ref FASTA         as for view.
    --no-limit-mem          as for view.
    -0, --zero-based        as for view; results will still
                            show 1-based coordinates.
    -H, --header            print a header row of column names.
    --schema                print the tables, columns and apb
                            functions available to QUERY, and
                            exit. Invalid with all other
                            arguments.
    --demo                  Query demo data.

 **IMPORTANT**:
  apb displays all coordinate data in
  1-based closed coordinates.

 Databases from SAM data and demo mode are created as a
 temporary database file and deleted on exit.
 Set $SQLITE_TMPDIR to control the temporary area used.

 On startup of view you will be focused at the in-app
 command prompt at the bottom of the TUI. Try typing "help"
 and submitting with Enter, or focus the read viewer
 with Esc and navigate with the arrow keys.
 Press Ctrl-C to quit.
)txt"
"\napb version " APB_VERSION "\n";
// clang-format on

enum class cli_mode_t : uint8_t { view, query };

// fields are only meaningful in the modes noted;
// parse_args rejects any set outside them
struct cli_args_t {
  cli_mode_t mode = cli_mode_t::view;

  // view, query (not --schema)
  bool demo = false;
  std::string locus;
  std::vector<std::filesystem::path> alnPaths;
  std::optional<std::filesystem::path> refPath = std::nullopt;
  bool zeroBased = false;
  bool limitMemUsage = true;
  // hidden; keep the ingested db at path
  std::optional<std::filesystem::path> keepPath = std::nullopt;

  // query
  bool schema = false;
  std::string query;
  bool header = false;

  // all modes
  std::optional<std::filesystem::path> logPath = std::nullopt;
  // hidden; immediate log writes for live trace
  bool autoflush = false;
};

static std::expected<cli_args_t, std::string> parse_args (
    int argc, char** argv
);
static std::expected<void, std::string> apply_settings (
    std::string_view list
);
static int run_query (
    sqlite3* conn, const std::string& query, bool header
);
static int print_schema();


int main (int argc, char** argv)
{
  /* setup */
  auto argRet = parse_args (argc, argv);
  if (!argRet) {
    std::cerr << argRet.error() << std::endl;
    return EXIT_FAILURE;
  }
  const cli_args_t& args = *argRet;
  apb_log::init (args.logPath, '\n', args.autoflush);
  Defer log_deinit ([]() { apb_log::deinit(); });

  /* config */
  // must configure before sqlite3 is initialised (which will happen
  // when database is initalised).
  if (const auto rc = sqlite3_config (SQLITE_CONFIG_MEMSTATUS, 1);
      rc != SQLITE_OK) {
    apb_log::log_push (
        "Could not enable sqlite3 memory reporting. Memory "
        "stats will be invalid"
    );
  }
  if (const auto rc = sqlite3_auto_extension (
          reinterpret_cast<void (*)()> (sqlite3_apbext_init)
      );
      rc != SQLITE_OK) {
    // FIXME: this needs to be shown more prominently than a log message.
    // May be very annoying for user. And also shouldn't be possible
    apb_log::log_push ("Could not register apbext sqlite3 extension");
  }

  if (args.schema) {
    return print_schema();
  }

  sqlite3* conn = nullptr;
  Defer db_shutdown ([&conn]() { sqlite3_close_v2 (conn); });

  const auto ingestRet = [&args]() -> conn_or_failmsg_t {
    if (args.demo) {
      return ingest_demo (args.keepPath);
    }
    APB_ASSERT (!args.locus.empty());
    APB_ASSERT (!args.alnPaths.empty());
    /* bounds */
    constexpr size_t kDepthLimit = DEPTH_LIMIT;
    constexpr size_t kBytesLimit =
        static_cast<size_t> (GB_LIMIT) * 1'000'000'000;
    return ingest_sam (
        args.keepPath, args.locus, args.zeroBased, args.alnPaths,
        args.refPath,
        args.limitMemUsage ? std::make_optional (kBytesLimit)
                           : std::nullopt,
        args.limitMemUsage ? std::make_optional (kDepthLimit)
                           : std::nullopt
    );
  }();
  if (!ingestRet) {
    std::cerr << "Error: " << ingestRet.error() << std::endl;
    return EXIT_FAILURE;
  }
  conn = *ingestRet;

  switch (args.mode) {
  case cli_mode_t::view:
    return run_tui (conn);
  case cli_mode_t::query:
    return run_query (conn, args.query, args.header);
  }
  APB_UNREACHABLE ("unhandled cli mode", static_cast<int> (args.mode));
}

// QRF xWrite callback
static int write_stdout (
    [[maybe_unused]] void* arg, const char* data, sqlite3_int64 n
)
{
  const auto len = static_cast<size_t> (n);
  if (std::fwrite (data, 1, len, stdout) != len) {
    return SQLITE_IOERR;
  }
  return SQLITE_OK;
}

// whether sql holds a statement; whitespace, comments and ';' don't count
static bool has_statement (sqlite3* conn, const char* sql)
{
  while (*sql != '\0') {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2 (conn, sql, -1, &stmt, &sql) != SQLITE_OK) {
      return true;
    }
    if (stmt != nullptr) {
      sqlite3_finalize (stmt);
      return true;
    }
  }
  return false;
}

// runs QUERY, a single statement, streaming results to stdout as CSV
static int run_query (sqlite3* conn, const std::string& query, bool header)
{
  sqlite3_stmt* stmt = nullptr;
  const char* tail = nullptr;
  if (sqlite3_prepare_v2 (conn, query.c_str(), -1, &stmt, &tail) !=
      SQLITE_OK) {
    std::cerr << "Error: " << sqlite3_errmsg (conn) << std::endl;
    return EXIT_FAILURE;
  }
  Defer stmt_cleanup ([&stmt]() { sqlite3_finalize (stmt); });
  if (stmt == nullptr) {
    std::cerr << "Error: QUERY contains no SQL statement" << std::endl;
    return EXIT_FAILURE;
  }
  if (has_statement (conn, tail)) {
    std::cerr << "Error: QUERY must be a single SQL statement"
              << std::endl;
    return EXIT_FAILURE;
  }

  // QRF_STYLE_Csv forces "\r\n"; this is its setup with "\n"
  sqlite3_qrf_spec spec{};
  spec.iVersion = 2;
  spec.eStyle = QRF_STYLE_List;
  spec.eText = QRF_TEXT_Csv;
  spec.eEsc = QRF_ESC_Off;
  spec.zColumnSep = const_cast<char*> (",");
  spec.zRowSep = const_cast<char*> ("\n");
  spec.zNull = const_cast<char*> ("");
  spec.bTitles = header ? QRF_Yes : QRF_No;
  spec.xWrite = write_stdout;

  char* errMsg = nullptr;
  Defer err_cleanup ([&errMsg]() { sqlite3_free (errMsg); });
  if (const auto rc = sqlite3_format_query_result (stmt, &spec, &errMsg);
      rc != SQLITE_OK) {
    std::cerr << "Error: "
              << (errMsg != nullptr ? errMsg : sqlite3_errstr (rc))
              << std::endl;
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

// FIXME: stub
static int print_schema()
{
  std::cerr << "apb query --schema: not yet implemented" << std::endl;
  return EXIT_FAILURE;
}

static std::optional<cli_mode_t> find_mode (std::string_view name)
{
  if (name == "view") {
    return cli_mode_t::view;
  }
  if (name == "query") {
    return cli_mode_t::query;
  }
  return std::nullopt;
}

// error message with the help text
static std::unexpected<std::string> usage_error (std::string_view msg)
{
  return std::unexpected (fmt::format ("{}\n\n{}", msg, cliHelp));
}

// unique, existing, non-directory paths
static std::expected<std::vector<std::filesystem::path>, std::string>
verify_aln_paths (std::span<const std::string> userPaths)
{
  std::vector<std::filesystem::path> alnUserPaths;
  std::vector<std::filesystem::path> alnAbsPaths;
  for (const auto& p : userPaths) {
    const std::filesystem::path thisUserPath{p};
    std::filesystem::path thisAbsPath;
    try {
      thisAbsPath = std::filesystem::canonical (thisUserPath);
    }
    catch (const std::exception& ex) {
      // will throw if, for example, path doesn't exist
      return std::unexpected (
          fmt::format (
              "Could not resolve path {} ({})", thisUserPath, ex.what()
          )
      );
    }
    if (std::filesystem::is_directory (thisAbsPath)) {
      return std::unexpected (
          fmt::format ("Path {} resolves to a directory", thisUserPath)
      );
    }
    const auto dupe = std::ranges::find (alnAbsPaths, thisAbsPath);
    if (dupe != alnAbsPaths.end()) {
      const auto dupeIdx =
          static_cast<size_t> (std::distance (alnAbsPaths.begin(), dupe));
      return std::unexpected (
          fmt::format (
              "Input paths {}, {} resolve to the same file! ({})",
              alnUserPaths[dupeIdx], thisUserPath, thisAbsPath
          )
      );
    }
    alnUserPaths.emplace_back (thisUserPath);
    alnAbsPaths.emplace_back (thisAbsPath);
  }
  return alnUserPaths;
}

// returns expected type/str since any failure
// is a top-level crash which can be fully described
// and should be exited upon.
static std::expected<cli_args_t, std::string> parse_args (
    int argc, char** argv
)
{
  // NOTE: helptext NOT built from
  // CLI; see helptext above. Confirm
  // they match when making changes.

  cli_args_t argsOut;
  std::optional<cli_mode_t> mode;
  std::vector<std::string> posArgV;
  // mode options seen, by name, for validation once mode is known
  std::optional<std::string_view>
      inputOpt;  // invalid with --demo/--schema
  std::optional<std::string_view> viewOpt;
  std::optional<std::string_view> queryOpt;  // other than --schema

  if (argc < 2) {
    return std::unexpected (std::string{cliHelp});
  }

// takes the next token as the value of option arg; rejects one that
// looks like a flag
#define OPT_VAL_OR_EXIT(_out)                                            \
  do {                                                                   \
    if (i + 1 >= argc || *argv[i + 1] == '-') {                          \
      return usage_error (fmt::format ("{} requires an argument", arg)); \
    }                                                                    \
    (_out) = argv[++i];                                                  \
  } while (false)

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];

    if (!arg.starts_with ("-")) {
      if (!mode) {
        mode = find_mode (arg);
        if (!mode) {
          return usage_error (
              fmt::format (
                  "unknown mode \"{}\"; expected `view` or `query`", arg
              )
          );
        }
        argsOut.mode = *mode;
      }
      else {
        posArgV.emplace_back (arg);
      }
      continue;
    }

    if (!posArgV.empty()) {
      return usage_error (
          fmt::format ("option {} after positional argument", arg)
      );
    }

    /* global */
    if (arg == "-h" || arg == "--help") {
      std::cout << cliHelp;
      std::exit (EXIT_SUCCESS);
    }
    else if (arg == "-v" || arg == "--version") {
      std::cout << APB_VERSION << "\n";
      std::exit (EXIT_SUCCESS);
    }
    else if (arg == "--manual") {
      std::cout << get_manual();
      std::exit (EXIT_SUCCESS);
    }
    else if (arg == "--log") {
      OPT_VAL_OR_EXIT (argsOut.logPath);
    }
    else if (arg == "--autoflush") {
      argsOut.autoflush = true;
    }
    else if (!mode) {
      return usage_error (
          fmt::format ("unrecognized argument {} before MODE", arg)
      );
    }

    /* input */
    else if (arg == "--demo") {
      argsOut.demo = true;
    }
    else if (arg == "-r" || arg == "--ref") {
      OPT_VAL_OR_EXIT (argsOut.refPath);
      inputOpt = arg;
    }
    else if (arg == "-0" || arg == "--zero-based") {
      argsOut.zeroBased = true;
      inputOpt = arg;
    }
    else if (arg == "--no-limit-mem") {
      argsOut.limitMemUsage = false;
      inputOpt = arg;
    }
    else if (arg == "--keep") {
      OPT_VAL_OR_EXIT (argsOut.keepPath);
    }

    /* view */
    else if (arg == "-s" || arg == "--settings") {
      std::string_view list;
      OPT_VAL_OR_EXIT (list);
      if (const auto ret = apply_settings (list); !ret) {
        return usage_error (fmt::format ("{}: {}", arg, ret.error()));
      }
      viewOpt = arg;
    }

    /* query */
    else if (arg == "-H" || arg == "--header") {
      argsOut.header = true;
      queryOpt = arg;
    }
    else if (arg == "--schema") {
      argsOut.schema = true;
    }

    else {
      return usage_error (fmt::format ("unrecognized argument: {}", arg));
    }
  }

#undef OPT_VAL_OR_EXIT

  /* validate */
  if (!mode) {
    return usage_error ("expected MODE (`view` or `query`)");
  }
  if (*mode != cli_mode_t::view && viewOpt) {
    return usage_error (
        fmt::format ("{} is only valid in view mode", *viewOpt)
    );
  }
  if (*mode != cli_mode_t::query && (queryOpt || argsOut.schema)) {
    return usage_error (
        fmt::format (
            "{} is only valid in query mode",
            queryOpt.value_or ("--schema")
        )
    );
  }

  if (argsOut.schema) {
    if (!posArgV.empty() || argsOut.demo || argsOut.keepPath || inputOpt ||
        queryOpt) {
      return usage_error ("--schema takes no other arguments");
    }
    return argsOut;
  }

  // QUERY precedes inputs
  std::span<const std::string> inputArgs{posArgV};
  if (*mode == cli_mode_t::query) {
    if (inputArgs.empty()) {
      return usage_error ("expected QUERY");
    }
    argsOut.query = inputArgs.front();
    inputArgs = inputArgs.subspan (1);
  }

  if (argsOut.demo) {
    if (inputOpt) {
      return usage_error (
          fmt::format ("{} is not valid with --demo", *inputOpt)
      );
    }
    if (!inputArgs.empty()) {
      return usage_error ("LOCUS ALN... are not valid with --demo");
    }
    return argsOut;
  }

  if (inputArgs.size() < 2) {
    return usage_error ("expected LOCUS ALN... (or --demo)");
  }
  if (inputArgs.size() - 1 > MAX_ALNS) {
    return usage_error (
        "apb takes a maximum of " STR (MAX_ALNS) " alignments"
    );
  }
  argsOut.locus = inputArgs.front();
  auto alnRet = verify_aln_paths (inputArgs.subspan (1));
  if (!alnRet) {
    return std::unexpected (alnRet.error());
  }
  argsOut.alnPaths = std::move (*alnRet);

  return argsOut;
}

// case-insensitive, ASCII only
static bool iequals (std::string_view a, std::string_view b)
{
  return std::ranges::equal (a, b, [] (unsigned char x, unsigned char y) {
    return std::tolower (x) == std::tolower (y);
  });
}

// sets the display toggles from LIST, OPTION=on|off,...
static std::expected<void, std::string> apply_settings (
    std::string_view list
)
{
  while (true) {
    const auto comma = list.find (',');
    const std::string_view setting = list.substr (0, comma);
    const auto eq = setting.find ('=');
    if (eq == std::string_view::npos) {
      return std::unexpected (
          fmt::format ("expected OPTION=on|off, got \"{}\"", setting)
      );
    }
    const auto toggle = find_toggle (setting.substr (0, eq));
    if (!toggle) {
      return std::unexpected (toggle.error());
    }
    const auto value = setting.substr (eq + 1);
    const bool on = iequals (value, "on");
    if (!on && !iequals (value, "off")) {
      return std::unexpected (
          fmt::format ("expected OPTION=on|off, got \"{}\"", setting)
      );
    }
    **toggle = on;
    if (comma == std::string_view::npos) {
      return {};
    }
    list.remove_prefix (comma + 1);
  }
}
