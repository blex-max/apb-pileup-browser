#include "query.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "apb_db/apb_db_schema.hpp"
#include "sqlite_col.hpp"
#include "tui_assert.hpp"
#include "utility/cleanup.hpp"

std::string PileupMetadata::to_string() const
{
  return fmt::format (
      "PileupMetadata{{contig: {}, pos: {}, start: {}, end: {}}}", contig,
      pos, start, end
  );
}

PileupMetadata get_locus_data (sqlite3* conn)
{
  sqlite3_stmt* o_stmt = NULL;
  if (const auto rc = sqlite3_prepare_v2 (
          conn, schema::MetaTableSelect::sql.data(),
          static_cast<int> (schema::MetaTableSelect::sql.size()), &o_stmt,
          NULL
      );
      rc != SQLITE_OK) {
    TUI_UNREACHABLE (
        fmt::format (
            "failed to prepare locus metadata query: {}",
            sqlite3_errmsg (conn)
        )
    );
  }
  Defer stmt_cleanup ([&]() { sqlite3_finalize (o_stmt); });

  if (const auto rc = sqlite3_step (o_stmt); rc != SQLITE_ROW) {
    TUI_UNREACHABLE (
        fmt::format (
            "failed to read locus metadata row: {}", sqlite3_errmsg (conn)
        )
    );
  }

  PileupMetadata out;
  out.contig = {
      reinterpret_cast<const char*> (
          sqlite3_column_text (o_stmt, schema::MetaTableSelect::contig)
      ),
      static_cast<size_t> (
          sqlite3_column_bytes (o_stmt, schema::MetaTableSelect::contig)
      )
  };

  out.pos = sqlite3_column_int64 (
      o_stmt, schema::MetaTableSelect::pileup_position
  );
  out.start = sqlite3_column_int64 (
      o_stmt, schema::MetaTableSelect::records_start
  );
  out.end =
      sqlite3_column_int64 (o_stmt, schema::MetaTableSelect::records_end);

  if (sqlite3_column_type (o_stmt, schema::MetaTableSelect::ref) !=
      SQLITE_NULL) {
    out.refSlice = std::string{
        reinterpret_cast<const char*> (
            sqlite3_column_text (o_stmt, schema::MetaTableSelect::ref)
        ),
        static_cast<size_t> (
            sqlite3_column_bytes (o_stmt, schema::MetaTableSelect::ref)
        )
    };
    TUI_ASSERT (!out.refSlice.value().empty());
  }

  out.nAln =
      sqlite3_column_int64 (o_stmt, schema::MetaTableSelect::n_sources);

  return out;
}

std::vector<AlnFile> get_aln_files (sqlite3* conn)
{
  sqlite3_stmt* o_stmt = nullptr;
  TUI_S3_EXPECT (
      sqlite3_prepare_v2 (
          conn,
          "SELECT a.id, a.source, a.has_contig, COALESCE (t.n, 0) "
          "FROM record_sources AS a LEFT JOIN "
          "(SELECT source_id, COUNT(*) AS n FROM sam_records "
          "GROUP BY source_id) AS t ON t.source_id = a.id "
          "ORDER BY a.id;",
          -1, &o_stmt, NULL
      ),
      SQLITE_OK
  );
  Defer stmt_cleanup ([&o_stmt]() { sqlite3_finalize (o_stmt); });

  std::vector<AlnFile> out;
  int rc;
  while ((rc = sqlite3_step (o_stmt)) == SQLITE_ROW) {
    out.push_back ({
        .id = sqlite3_column_int64 (o_stmt, 0),
        .path = col_text (o_stmt, 1).value_or ("*"),
        .hasContig = sqlite3_column_int (o_stmt, 2) != 0,
        .nTotal = static_cast<uint64_t> (sqlite3_column_int64 (o_stmt, 3)),
        .nQuery = 0,
    });
  }
  TUI_ASSERT (rc == SQLITE_DONE, rc);
  return out;
}

int create_tui_records_view (sqlite3* conn)
{
  // NOTE: when the viewer shows nearby reads, add
  // `pileup_id IS NOT NULL AS aligned_to_locus` (shifts UserReadViewSelect)
  constexpr std::string_view sqlCreateTuiView = R"sql(
    CREATE TEMP VIEW tui_records AS
      SELECT
        r.*,
        -- '=' if mate on the db contig, per SAM RNEXT;
        -- all records share that contig
        CASE WHEN c.contig = (SELECT contig FROM locus_metadata)
          THEN '='
          ELSE c.contig
        END AS mtid,
        p.qpos, p.indel, p.is_del, p.is_refskip,
        -- base/basequal at pileup position; NULL if deleted/refskip or no pileup row
        CASE WHEN p.is_del = 0 AND p.is_refskip = 0
          THEN substr (r.seq, p.qpos, 1)
        END AS base,
        CASE WHEN p.is_del = 0 AND p.is_refskip = 0
          THEN unicode (substr (r.qual, p.qpos, 1)) - 33
        END AS basequal,
        s.source
      FROM sam_records r
      LEFT JOIN pileup_records p ON p.id = r.pileup_id
      LEFT JOIN record_sources s ON s.id = r.source_id
      LEFT JOIN contigs c ON c.id = r.mtid_id;
  )sql";
  return sqlite3_exec (conn, sqlCreateTuiView.data(), NULL, NULL, NULL);
}

namespace tui_state::db {

// FIXME: it would be more convenient for testing etc.
// to take a context object of ptrs to all relevant globals
int set_query (const QueryFragments& query)
{
  // // FIXME: NOV 29TH this is as far as I got with displaying arbitrary
  // // cols before realising it's not the most important thing to focus
  // // on before I leave. I also realised that a better way to get the
  // // alias for each column, and thereby support `f foo` style aliasing
  // // also might be to prepare a throwaway select statement in the command,
  // // use get column name, and if the result == the token | the token - quotes,
  // // then no alias was used. But I need to check this. I definitely want to
  // // keep the toggling-columns interface, so it is necessary to lex the input
  // // check for dups, check for shadowing of preexisting columns, and add/remove
  // // individual tokens. Aliases are mandatory all terms except those which
  // // refer only to prexisting columns. This ensures I can reliably identify
  // // columns for toggling and avoids the USER getting confused about
  // // the name of the column needing to be quoted if it's called e.g.
  // // "basequal > 20"...

  /* Prepare raw sql strings from user query */
  // Materialise temp table of ordered rowids of `tui_records` from user
  // query, to avoid paying the cost of sorting every frame, and on
  // that table materialse aliased user-specified columns so they are
  // available to retrieve when joined back to tui_records for display.
  std::string sqlCreateQueryTable =
      "CREATE TEMP TABLE new_ordered_query AS SELECT id, source_id";
  // Replace temp table from previous query, if it exists.
  constexpr std::string_view sqlReplaceQueryTable =
      R"sql(DROP TABLE IF EXISTS ordered_query; ALTER TABLE new_ordered_query RENAME TO ordered_query;)sql";
  // measure max width needed for each user-specified column to display in table pane.
  std::string sqlGetMaxUserColWidths = "SELECT ";
  // create paging statment display with fixed prefix for retreiving mandatory
  // columns and appending any user-specified columns.
  std::string sqlTuiDisplayQuery{display_stmt_spec_t::sqlDisplayPrefix};

  constexpr std::string_view commaSpace = ", ";
  for (size_t i = 0; i < query.select.size(); i++) {
    const auto& selTerm = query.select[i];
    if (selTerm.asAlias != std::nullopt) {
      sqlCreateQueryTable += commaSpace;
      sqlCreateQueryTable += selTerm.tok;
      sqlTuiDisplayQuery += commaSpace;
      sqlTuiDisplayQuery += selTerm.tok;
    }
    if (i > 0) {
      // GetMax has no mandatory columns, so
      // the inital element does not need a
      // preceeding separator
      sqlGetMaxUserColWidths += commaSpace;
    }
    sqlGetMaxUserColWidths += fmt::format ("max(length({}))", selTerm.tok);
  }
  // The following two statements are now complete:
  sqlGetMaxUserColWidths +=
      " FROM ordered_query JOIN tui_records r ON r.id = o.id;";
  // For pagin display, statement wherein the starting row (offset) and number
  // of rows to be retrieved can be set by bind parameters `?1` and `?2` respectively,
  // allowing per-frame retrieval of only the tranche of reads which is
  // currently to be displayed on screen.
  sqlTuiDisplayQuery +=
      " FROM ordered_query JOIN tui_records r ON r.id = o.id WHERE "
      "o.rowid > ?1 ORDER BY o.rowid LIMIT ?2;";
  // The query table will be further extended with any user-specified filters and sorts.
  sqlCreateQueryTable += " FROM tui_records ";

  // build WHERE
  if (!query.where.empty()) {
    sqlCreateQueryTable.append ("WHERE ");
    sqlCreateQueryTable.append (query.where);
    // add newline to avoid issues from user sql e.g. trailing
    // -- comment
    sqlCreateQueryTable.append ("\n");
  }

  // order by source is mandatory for purposes
  // of multi-alignment view. Irrelevant
  // for single-file view.
  sqlCreateQueryTable.append (" ORDER BY source_id");
  if (!query.orderBy.empty()) {
    sqlCreateQueryTable.append (", ");
    sqlCreateQueryTable.append (query.orderBy);
    sqlCreateQueryTable.append ("\n");
  }
  // All raw sql now complete
  sqlCreateQueryTable += ";";

  DLOG (
      fmt::format (
          "After appending user terms, temp table creation "
          "statement is: {}",
          sqlCreateQueryTable
      )
  );

  {
    sqlite3_stmt* o_createTblStmt = nullptr;
    Defer stmt_cleanup ([&o_createTblStmt]() {
      sqlite3_finalize (o_createTblStmt);
    });
    if (const auto rc = sqlite3_prepare_v2 (
            conn, sqlCreateQueryTable.data(), -1, &o_createTblStmt, NULL
        );
        rc != SQLITE_OK) {
      return rc;
    }
    // FIXME: should source_id be indexed to speed up table creation?
    if (const auto rc = sqlite3_step (o_createTblStmt);
        rc != SQLITE_DONE) {
      return rc;
    }
  }

  /* emplace new user query table */
  sqlite3_reset (displayStmt);  // reset, since stmt references old table
  if (const auto rc =
          sqlite3_exec (conn, sqlReplaceQueryTable, NULL, NULL, NULL);
      rc != SQLITE_OK) {
    // DROP will fail if there are any active statements.
    // This shouldn't be possible - it is just defensive
    if (rc == SQLITE_LOCKED || rc == SQLITE_BUSY) {
      std::string busySql;
      for (auto* s = sqlite3_next_stmt (conn, nullptr); s != nullptr;
           s = sqlite3_next_stmt (conn, s)) {
        if (sqlite3_stmt_busy (s) != 0) {
          busySql += fmt::format ("\n  {}", sqlite3_sql (s));
        }
      }
      TUI_UNREACHABLE (
          "failed to drop previous query: active statements", rc,
          sqlite3_errstr (rc), sqlite3_errmsg (conn), busySql
      );
    }
    TUI_UNREACHABLE (
        "failed to drop previous query", rc, sqlite3_errstr (rc),
        sqlite3_errmsg (conn)
    );
  }

  /* count number of rows (reads) in new query */
  int64_t queryRowCount = 0;
  {
    sqlite3_stmt* o_queryRowCountStmt = nullptr;
    TUI_S3_EXPECT (
        sqlite3_prepare_v2 (
            conn, "SELECT COUNT(*) FROM ordered_query;", -1,
            &o_queryRowCountStmt, NULL
        ),
        SQLITE_OK
    );
    Defer cleanup ([&o_queryRowCountStmt]() {
      sqlite3_finalize (o_queryRowCountStmt);
    });
    TUI_S3_EXPECT (sqlite3_step (o_queryRowCountStmt), SQLITE_ROW);
    queryRowCount = sqlite3_column_int64 (o_queryRowCountStmt, 0);
    TUI_ASSERT (queryRowCount >= 0);
  }

  /* count reads per file in new query */
  if (!alnFiles.empty()) {
    for (auto& file : alnFiles) {
      file.nQuery = 0;
    }
    sqlite3_stmt* o_countStmt = nullptr;
    TUI_S3_EXPECT (
        sqlite3_prepare_v2 (
            conn,
            "SELECT source_id, COUNT(*) FROM ordered_query "
            "GROUP BY source_id;",
            -1, &o_countStmt, NULL
        ),
        SQLITE_OK
    );
    Defer countStmt_cleanup ([&o_countStmt]() {
      sqlite3_finalize (o_countStmt);
    });
    int rc;
    while ((rc = sqlite3_step (o_countStmt)) == SQLITE_ROW) {
      const auto id = sqlite3_column_int64 (o_countStmt, 0);
      const auto file = std::ranges::find (alnFiles, id, &AlnFile::id);
      TUI_ASSERT (file != alnFiles.end(), id);
      file->nQuery =
          static_cast<uint64_t> (sqlite3_column_int64 (o_countStmt, 1));
    }
    TUI_ASSERT (rc == SQLITE_DONE, rc);
  }

  /* get user col widths */
  {
    sqlite3_stmt* o_widthStmt = nullptr;
    TUI_S3_EXPECT (
        sqlite3_prepare_v2 (
            conn, sqlGetMaxUserColWidths.c_str(), -1, &o_widthStmt, NULL
        ),
        SQLITE_OK
    );
    Defer cleanup ([&o_widthStmt]() { sqlite3_finalize (o_widthStmt); });
    TUI_S3_EXPECT (sqlite3_step (o_widthStmt), SQLITE_ROW);
    const auto nCol = sqlite3_column_count (o_widthStmt);
    TUI_ASSERT (nCol == query.select.size());
    for (int i = 0; i < nCol; ++i) {
      // TODO: where am I storing this?
      sqlite3_column_int (o_widthStmt, i);
    }
  }

  /* prepare display statement */
  sqlite3_stmt* br_newDisplayStmt = nullptr;
  TUI_S3_EXPECT (
      sqlite3_prepare_v2 (
          conn, sqlTuiDisplayQuery.c_str(), -1, &br_newDisplayStmt, NULL
      ),
      SQLITE_OK
  );

  sqlite3_finalize (displayStmt);
  displayStmt = br_newDisplayStmt;

  // FIXME: separate select terms from filter terms for the sake of undo stack (randomly placed),
  // or improve undo stack management
  while (queryUndoStack.size() > 7) {
    queryUndoStack.erase (begin (queryUndoStack));
  }
  queryUndoStack.push_back (userQuery);
  userQuery = query;
  displayScrollOffset = 0;  // reset row view
  nQueryRows = static_cast<uint64_t> (queryRowCount);

  return SQLITE_OK;
}

}  // namespace tui_state::db

#ifndef DOCTEST_CONFIG_DISABLE

#include "apb_db/apb_db_core.hpp"
#include "doctest.h"
#include "fixtures.hpp"

namespace {

namespace g_db = tui_state::db;

// qnames of the page the render loop would fetch
std::vector<std::string> fetch_page_qnames (int64_t offset, int64_t limit)
{
  sqlite3_stmt* stmt = g_db::displayStmt;
  sqlite3_reset (stmt);
  sqlite3_bind_int64 (stmt, 1, offset);
  sqlite3_bind_int64 (stmt, 2, limit);
  std::vector<std::string> out;
  while (sqlite3_step (stmt) == SQLITE_ROW) {
    out.emplace_back (
        col_text (stmt, schema::UserReadViewSelect::qname).value_or ("*")
    );
  }
  sqlite3_reset (stmt);
  return out;
}

// finalize before close, and null both, so repeat calls are no-ops
void reset_db_globals()
{
  sqlite3_finalize (g_db::displayStmt);
  g_db::displayStmt = nullptr;
  sqlite3_close_v2 (g_db::conn);
  g_db::conn = nullptr;
}

}  // namespace

// FIXME: complete implemententation here!
TEST_CASE ("set_query behaviour")
{
  Defer backstop_cleanup (reset_db_globals);
  SUBCASE ("Behaviour expectatations in normal use")
  {
    // wipe any existing data, set up fresh db for test
    reset_db_globals();
    REQUIRE (sqlite3_open (":memory:", &g_db::conn) == SQLITE_OK);
    Defer db_cleanup (reset_db_globals);
    REQUIRE (apb_create_schema (g_db::conn) == SQLITE_OK);
    REQUIRE (create_tui_records_view (g_db::conn) == SQLITE_OK);
    //FIXME get locus data
#define DEF_TEST_REC(test_qname, test_mapq) \
  test::TestRecord{                         \
      .qname = (test_qname),                \
      .flag = 99,                           \
      .mapQ = (test_mapq),                  \
      .start_0ho = 100,                     \
      .end_0ho = 200                        \
  }
    const auto testAlns = std::to_array<test::TestAln> ({
        test::TestAln{
            "test1.bam",
            std::vector<test::TestRecord>{
                DEF_TEST_REC ("read1_f1", 51),
                DEF_TEST_REC ("read2_f1", 50),
                DEF_TEST_REC ("read3_f1", 49),
            },
            true
        },
        test::TestAln{
            "test2.bam",
            std::vector<test::TestRecord>{
                DEF_TEST_REC ("read1_f2", 30),
                DEF_TEST_REC ("read2_f2", 70),
                DEF_TEST_REC ("read3_f2", 80),
            },
            true
        },
        test::TestAln{"no_reads.bam", std::nullopt, true},
        test::TestAln{"no_contig.bam", std::nullopt, false},
    });
#undef DEF_TEST_REC

    test::seed_conn_with_reads (
        g_db::conn, testAlns, "test-chr", 150, true
    );

    SUBCASE ("Basic where works as expected during paging")
    {
      REQUIRE (g_db::set_query ({}) == SQLITE_OK);
      REQUIRE (g_db::nQueryRows == 6);

      // leave the old stmt mid-iteration, as render does when the page fills
      sqlite3_reset (g_db::displayStmt);
      sqlite3_bind_int64 (g_db::displayStmt, 1, 0);
      sqlite3_bind_int64 (g_db::displayStmt, 2, 10);
      REQUIRE (sqlite3_step (g_db::displayStmt) == SQLITE_ROW);

      REQUIRE (
          g_db::set_query (
              {.where = {"qname = 'read2_f1'"}, .orderBy = {}}
          ) == SQLITE_OK
      );
      CHECK (g_db::nQueryRows == 1);
      CHECK (
          fetch_page_qnames (0, 10) == std::vector<std::string>{"read2_f1"}
      );
    }
    SUBCASE ("ordering uses source as primary sort key")
    {
      REQUIRE (
          g_db::set_query ({.where = {}, .orderBy = {"mapq DESC"}}) ==
          SQLITE_OK
      );
      CHECK (g_db::nQueryRows == 6);
      CHECK (
          fetch_page_qnames (0, 10) == std::vector<std::string>{
                                           "read1_f1",
                                           "read2_f1",
                                           "read3_f1",
                                           "read3_f2",
                                           "read2_f2",
                                           "read1_f2",
                                       }
      );
    }
    SUBCASE ("failure leaves active query untouched")
    {
      const auto* const stmtBefore = g_db::displayStmt;
      const auto pageBefore = fetch_page_qnames (0, 10);
      const auto nRowsBefore = g_db::nQueryRows;

      REQUIRE (
          g_db::set_query ({.where = {"nonsense &Daflkj ="}}) != SQLITE_OK
      );

      CHECK (g_db::displayStmt == stmtBefore);
      CHECK (g_db::nQueryRows == nRowsBefore);
      CHECK (fetch_page_qnames (0, 10) == pageBefore);
    }
    SUBCASE ("per-file read counts")
    {
      g_db::alnFiles = get_aln_files (g_db::conn);
      Defer files_cleanup ([]() { g_db::alnFiles.clear(); });
      const auto& files = g_db::alnFiles;
      REQUIRE (files.size() == 4);
      CHECK (files[2].path == "no_reads.bam");
      CHECK (files[2].hasContig);
      CHECK_FALSE (files[3].hasContig);
      CHECK (files[0].nTotal == 3);
      CHECK (files[1].nTotal == 3);
      CHECK (files[2].nTotal == 0);
      CHECK (files[3].nTotal == 0);

      REQUIRE (
          g_db::set_query ({.where = {"qname = 'read2_f1'"}}) == SQLITE_OK
      );
      CHECK (files[0].nQuery == 1);
      CHECK (files[1].nQuery == 0);
      // 1 read, then 3 files without reads
      CHECK (g_db::nScrollRows() == 4);
    }
  }
}

#endif  // DOCTEST_CONFIG_DISABLE
