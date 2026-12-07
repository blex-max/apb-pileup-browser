#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// NOTE: is this the right place to define this?
// Good enough.
struct apb_sel_term_t {
  // raw term
  std::string tok;
  // name as derived by sqlite3_column_name.
  // May be identical to tok.
  std::string identifier;
  // tok is just a un/quoted identifier
  // for a pre-existing column, rather than
  // `expr alias`.
  bool tokIsIdentifier = false;
};

enum class ExecStatus : uint8_t { success, fail, unknown };
std::pair<ExecStatus, std::string> exec_cmd (std::string_view call);

// The display toggle named by an unambiguous prefix of
// a `toggle` option, or an error message.
std::expected<bool*, std::string> find_toggle (std::string_view name);

// Exposed so manual.cpp can build
// Command Reference table.
std::vector<std::string> build_cmd_ref_table();
