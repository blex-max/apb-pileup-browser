#include "apb_sqlite_ext/apb_ext_core.h"

#include <htslib/sam.h>

#include <array>
#include <cstdint>
#include <string_view>

#include "doctest.h"
#include "utility/stringify.hpp"

// namespace {

// // 10M5D10M; ref span [100, 125)
// constexpr std::array<uint32_t, 3> kCig{
//     bam_cigar_gen (10, BAM_CMATCH),
//     bam_cigar_gen (5, BAM_CDEL),
//     bam_cigar_gen (10, BAM_CMATCH),
// };
// constexpr int64_t kReadGStart_0ho = 100;

// apb_op_at_res op_at (int64_t atGPos_0ho, std::string_view pattern)
// {
//   return apb_op_at_impl (
//       kReadGStart_0ho, kCig.data(), kCig.size(), atGPos_0ho,
//       reinterpret_cast<const unsigned char*> (pattern.data()), pattern.size()
//   );
// }

// }  // namespace

// TEST_CASE ("apb_op_at_impl")
// {
//   SUBCASE ("position outside read is not a match")
//   {
//     CHECK (op_at (99, "10M") == APB_OP_NO);
//     CHECK (op_at (125, "10M") == APB_OP_NO);
//   }

//   SUBCASE ("pattern matches op containing position")
//   {
//     CHECK (op_at (109, "10M") == APB_OP_YES);  // last base of op
//     CHECK (op_at (110, "5D") == APB_OP_YES);   // first base of op
//     CHECK (op_at (115, "10M") == APB_OP_YES);
//     CHECK (op_at (124, "10M") == APB_OP_YES);
//     CHECK (op_at (110, "5D10M") == APB_OP_YES);
//   }

//   SUBCASE ("pattern does not match")
//   {
//     CHECK (op_at (109, "5D") == APB_OP_NO);
//     CHECK (op_at (110, "5D11M") == APB_OP_NO);
//     CHECK (op_at (110, "5D10M5M") == APB_OP_NO);  // runs past cigar end
//   }

//   SUBCASE ("malformed pattern")
//   {
//     CHECK (op_at (110, "5Q") == APB_OP_BAD_PATTERN);
//     CHECK (op_at (110, "D") == APB_OP_BAD_PATTERN);
//     CHECK (op_at (110, "5") == APB_OP_BAD_PATTERN);
//     CHECK (op_at (110, "5D3") == APB_OP_BAD_PATTERN);
//     CHECK (op_at (109, "5D?") == APB_OP_BAD_PATTERN);
//     CHECK (op_at (99, "5Q") == APB_OP_BAD_PATTERN);  // regardless of position
//   }
// }

TEST_CASE (NAME_OF (apb_base_at))
{
  const std::array<uint32_t, 3> cig{
      bam_cigar_gen (5, BAM_CMATCH),
      bam_cigar_gen (2, BAM_CDEL),
      bam_cigar_gen (1, BAM_CMATCH),
  };

  const int64_t readStart = 100;
  std::string_view seq = "ACTGNC";

  REQUIRE (apb_base_at (
      readStart, cig.data(), cig.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 102, 'T'
  ));
  REQUIRE (!apb_base_at (
      readStart, cig.data(), cig.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 102, 'A'
  ));

  REQUIRE (apb_base_at (
      readStart, cig.data(), cig.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 104, 'N'
  ));
  REQUIRE (!apb_base_at (
      readStart, cig.data(), cig.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 104, 'C'
  ));

  REQUIRE (apb_base_at (
      readStart, cig.data(), cig.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 105, '.'
  ));
  REQUIRE (apb_base_at (
      readStart, cig.data(), cig.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 105, '-'
  ));

  const std::array<uint32_t, 3> cigN{
      bam_cigar_gen (5, BAM_CMATCH),
      bam_cigar_gen (2, BAM_CREF_SKIP),
      bam_cigar_gen (1, BAM_CMATCH),
  };
  REQUIRE (apb_base_at (
      readStart, cigN.data(), cigN.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 105, '-'
  ));
  REQUIRE (!apb_base_at (
      readStart, cigN.data(), cigN.size(),
      reinterpret_cast<const unsigned char*> (seq.data()), 107, '-'
  ));
}
