#pragma once

#include <sqlite3.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/parse_select.hpp"

// User-supplied query components input at command prompt
struct QueryFragments {
  std::vector<apb_sel_term_t> select;
  std::string where;
  std::string orderBy;
};

// locus metadata as extracted from db.
// 1-indexed!
struct PileupMetadata {
  std::string contig;
  int64_t pos =
      -1;  // 1-based pileup position, per locus_metadata.pileup_position
  int64_t start = -1;
  int64_t end = -1;
  std::optional<std::string> refSlice;
  int64_t nAln = -1;

  // Should be redundant with metadata's schema CHECK constraints
  // (apb_db_schema.hpp) - kept as a backstop.
  bool valid() const noexcept
  {
    return !contig.empty() && start > 0 && end >= start && pos >= start &&
           pos <= end && nAln > 0 &&
           (!refSlice || std::ssize (*refSlice) == end - start + 1);
  }

  std::string to_string() const;
};
// Get locus metadata from db. Asserts internally; only call once
// locus metadata is known to exist.
PileupMetadata get_locus_data (sqlite3* conn);

// An alignment file, with its read counts
struct AlnFile {
  int64_t id;  // record_sources id
  std::string path;
  bool hasContig;
  uint64_t nTotal;  // reads at locus
  uint64_t nQuery;  // reads in current query, set by set_query
};
// Get alignment files from db, in source order
std::vector<AlnFile> get_aln_files (sqlite3* conn);

// Create the tui_records VIEW the TUI queries against.
// Returns sqlite3 integer code
[[nodiscard]] int create_tui_records_view (sqlite3* conn);

namespace tui_state::db {

// ALL MANAGED BY set_query()
inline constinit sqlite3* conn = nullptr;
inline constinit QueryFragments userQuery;
inline constinit std::vector<QueryFragments> queryUndoStack;

struct display_stmt_spec_t {
  enum idx_t : uint8_t {
    start = 0,
    cig32,
    seq,
    qual,
    source_id,
  };
  static constexpr std::string_view sqlDisplayPrefix =
      "SELECT r.start, r.cig32, r.seq, r.qual, r.source_id";
};
inline constinit sqlite3_stmt* displayStmt = nullptr;

inline constinit uint64_t nQueryRows = 0;  // rows in current query table
inline constinit int32_t displayScrollOffset = 0;
inline constinit uint64_t dbTotalRows = 0;

// Multi-aln only, else empty. Files with no reads in the
// current query are displayed after the reads, counted as
// scrollable rows.
inline constinit std::vector<AlnFile> alnFiles;

// Replace the active query with `clause`.
// On failure extra details are available from sqlite3_errmsg (conn).
// Returns sqlite3 integer code
[[nodiscard]] int set_query (const QueryFragments& newQuery);

// total scrollable rows: reads, then files with none in query
inline uint64_t nScrollRows()
{
  return nQueryRows + static_cast<uint64_t> (std::ranges::count (
                          alnFiles, uint64_t{0}, &AlnFile::nQuery
                      ));
}

inline constinit PileupMetadata
    locusInfo;  // cached metadata-table row; queried once at init()

}  // namespace tui_state::db
