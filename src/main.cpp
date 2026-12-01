#include <fmt/format.h>
#include <fmt/std.h>
#include <qrf.h>
#include <sqlite3.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <climits>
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
#include <system_error>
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
                          locus, printing results to stdout.

view:
  usage: apb view [options] ALN... LOCUS
         apb view [options] --demo

  arguments:
    ALN...    alignment file/s (sam/bam/cram).
    LOCUS     genomic locus, e.g. chr1:12345 (1-based).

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
    --manual                Print the manual for apb view
                            and exit.
    --demo                  View demo data.

query:
  usage: apb query [options] ALN... LOCUS QUERY
         apb query [options] --demo QUERY

  arguments:
    ALN...    as for view.
    LOCUS     as for view.
    QUERY     SQL query.

  options:
    -r, --ref FASTA         as for view.
    --no-limit-mem          as for view.
    -0, --zero-based        as for view; results will still
                            show 1-based coordinates.
    --json                  print results as JSON, one object
                            per row.
    --wrap                  wrap columns to fit the terminal.
                            Invalid with --json.
    --manual                Print the manual for apb query
                            and exit.
    --demo                  Query demo data.

 `--` may be used to indicate end of options and start of
 positional arguments.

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

  // view, query
  bool demo = false;
  std::string locus;
  std::vector<std::filesystem::path> alnPaths;
  std::optional<std::filesystem::path> refPath = std::nullopt;
  bool zeroBased = false;
  bool limitMemUsage = true;
  // hidden; keep the ingested db at path
  std::optional<std::filesystem::path> keepPath = std::nullopt;

  // query
  std::string query;
  bool json = false;
  bool wrap = false;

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
    sqlite3* conn, const std::string& query, bool json, bool wrap
);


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
    return run_query (conn, args.query, args.json, args.wrap);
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

// columns of the terminal on stdout; 0 if not a terminal
static short terminal_width()
{
  winsize ws{};
  if (ioctl (STDOUT_FILENO, TIOCGWINSZ, &ws) != 0) {
    return 0;
  }
  return static_cast<short> (std::min<int> (ws.ws_col, SHRT_MAX));
}

// runs QUERY, a single statement, printing results to stdout
static int run_query (
    sqlite3* conn, const std::string& query, bool json, bool wrap
)
{
  // user-facing view hides internal columns
  // TODO: document
  constexpr std::string_view sqlCreateReadsView = R"sql(
    CREATE TEMP VIEW reads AS
      SELECT
        r.id, s.source, r.qname, r.flag, r.start, r.end, r.mapq, r.cigar,
        -- '=' if mate on the db contig, per SAM RNEXT;
        -- all records share that contig
        CASE WHEN c.contig = (SELECT contig FROM locus_metadata)
          THEN '='
          ELSE c.contig
        END AS mtid,
        r.mstart, r.seq, r.qual, r.tags,
        p.qpos,
        -- base/basequal at pileup position; NULL if deleted/refskip or no pileup row
        CASE WHEN p.is_del = 0 AND p.is_refskip = 0
          THEN substr (r.seq, p.qpos, 1)
        END AS base,
        CASE WHEN p.is_del = 0 AND p.is_refskip = 0
          THEN unicode (substr (r.qual, p.qpos, 1)) - 33
        END AS basequal,
        p.indel, p.is_del, p.is_refskip
      FROM sam_records r
      LEFT JOIN pileup_records p ON p.id = r.pileup_id
      LEFT JOIN record_sources s ON s.id = r.source_id
      LEFT JOIN contigs c ON c.id = r.mtid_id;
  )sql";
  if (sqlite3_exec (conn, sqlCreateReadsView.data(), NULL, NULL, NULL) !=
      SQLITE_OK) {
    std::cerr << "Error: could not create reads view: "
              << sqlite3_errmsg (conn) << std::endl;
    return EXIT_FAILURE;
  }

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

  sqlite3_qrf_spec spec{};
  spec.iVersion = 2;
  spec.xWrite = write_stdout;
  if (json) {
    // FIXME: reject duplicate column names; they give duplicate keys
    spec.eStyle = QRF_STYLE_JObject;
  }
  else {
    // buffers the whole result to size columns
    spec.eStyle = QRF_STYLE_Column;
    spec.zNull = const_cast<char*> ("NULL");
    if (wrap) {
      spec.nScreenWidth = terminal_width();
    }
  }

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
    for (size_t j = 0; j < alnAbsPaths.size(); ++j) {
      if (alnAbsPaths[j] == thisAbsPath) {
        return std::unexpected (
            fmt::format (
                "Input paths {}, {} resolve to the same file! ({})",
                alnUserPaths[j], thisUserPath, thisAbsPath
            )
        );
      }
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
  std::optional<std::string_view> inputOpt;  // invalid with --demo
  std::optional<std::string_view> viewOpt;
  std::optional<std::string_view> queryOpt;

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

  // after `--`, all arguments are positional, e.g. a QUERY starting "--"
  bool optsEnded = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];

    if (arg == "--" && !optsEnded) {
      if (!mode) {
        return usage_error ("-- is only valid after MODE");
      }
      optsEnded = true;
      continue;
    }
    if (optsEnded || !arg.starts_with ("-")) {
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
      if (mode) {
        // FIXME: stub; print only the mode's part of the manual.
        // The query manual should give examples, e.g. GROUP BY an RG
        // tag and counting some property per group.
        std::cerr << "Note: manuals for apb MODE are not yet written; "
                     "printing the full manual."
                  << std::endl;
      }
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
    else if (arg == "--json") {
      argsOut.json = true;
      queryOpt = arg;
    }
    else if (arg == "--wrap") {
      argsOut.wrap = true;
      queryOpt = arg;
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
  if (*mode != cli_mode_t::query && queryOpt) {
    return usage_error (
        fmt::format ("{} is only valid in query mode", *queryOpt)
    );
  }
  if (argsOut.json && argsOut.wrap) {
    return usage_error ("--wrap is not valid with --json");
  }

  // ALN... LOCUS [QUERY]. Locus after files as in samtools/tabix, and
  // nearer the end of the line, as it changes more often than the files.
  std::span<const std::string> inputArgs{posArgV};
  if (*mode == cli_mode_t::query) {
    if (inputArgs.empty()) {
      return usage_error ("expected QUERY");
    }
    argsOut.query = inputArgs.back();
    inputArgs = inputArgs.first (inputArgs.size() - 1);
  }

  if (argsOut.demo) {
    if (inputOpt) {
      return usage_error (
          fmt::format ("{} is not valid with --demo", *inputOpt)
      );
    }
    if (!inputArgs.empty()) {
      return usage_error ("ALN... LOCUS are not valid with --demo");
    }
    return argsOut;
  }

  if (inputArgs.size() < 2) {
    return usage_error (
        *mode == cli_mode_t::query
            ? "expected ALN... LOCUS QUERY (or --demo QUERY)"
            : "expected ALN... LOCUS (or --demo)"
    );
  }
  if (inputArgs.size() - 1 > MAX_ALNS) {
    return usage_error (
        "apb takes a maximum of " STR (MAX_ALNS) " alignments"
    );
  }
  argsOut.locus = inputArgs.back();
  // a missing LOCUS or QUERY leaves an ALN in LOCUS
  if (std::error_code ec; std::filesystem::exists (argsOut.locus, ec)) {
    return std::unexpected (
        fmt::format (
            "LOCUS \"{}\" is an existing file; did you forget {}?",
            argsOut.locus,
            *mode == cli_mode_t::query ? "LOCUS or QUERY" : "LOCUS"
        )
    );
  }
  auto alnRet = verify_aln_paths (inputArgs.first (inputArgs.size() - 1));
  if (!alnRet) {
    return std::unexpected (alnRet.error());
  }
  argsOut.alnPaths = std::move (*alnRet);

  return argsOut;
}

// case-insensitive, ASCII only
static bool iequals (std::string_view a, std::string_view b)
{
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower (static_cast<unsigned char> (a[i])) !=
        std::tolower (static_cast<unsigned char> (b[i]))) {
      return false;
    }
  }
  return true;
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
