#include "apb_ext_core.h"

#include <htslib/sam.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>


typedef uint16_t op_bitfield_t;
// TODO: str->term transform fn
typedef struct apb_cig_pattern_term_t {
  // abs min length of operation is 1 by defintion.
  int lenMin;
  // -1 = no max, and lenMin is then exact specification of length.
  int lenMax;
  // bitfield for BAM_C* ops MATCH through DIFF
  // bit 0 (rightmost bit) = MATCH
  // bit 1 = INS
  // bit 2 = DEL
  // bit 3 = REF_SKIP
  // bit 4 = SOFT_CLIP
  // bit 5 = HARD_CLIP
  // bit 6 = PAD
  // bit 7 = EQUAL
  // bit 8 = DIFF
  // All bits clear = any op
  // NOTE: relies on htslib macro definitions
  // being 0-9 for BAM_CMATCH-BAM_CDIFF (htslib/sam.h)
  op_bitfield_t opBits;
} apb_cig_pattern_term_t;


// If extant, does the base in `seq` aligned to `gPos_0ho`
// match `base`? Passing `.` or `-` to `base indicates` a
// deletion.
bool apb_base_at (
    int64_t readGStart_0ho, const uint32_t* const cigTarget,
    size_t nTargetOp, const unsigned char* seqTarget, int64_t gPos_0ho,
    unsigned char base
)
{
  if (gPos_0ho < readGStart_0ho) {
    return false;
  }
  if (readGStart_0ho + bam_cigar2rlen ((int)nTargetOp, cigTarget) <=
      gPos_0ho) {
    return false;
  }

  const uint32_t* posOp = NULL;
  int64_t iQuery = 0;
  int64_t iRef = readGStart_0ho;
  {
    for (size_t i = 0; i < nTargetOp; i++) {
      const uint32_t* iOp = &cigTarget[i];
      const int64_t iOpLen = bam_cigar_oplen (*iOp);
      const uint32_t iConsumeType = bam_cigar_type (*iOp);
      // FIXME: double check consumption bits
      if ((iConsumeType & 0b10) != 0U) {
        // consumes ref
        if ((iRef + iOpLen) > gPos_0ho) {
          // iOp contains requested genomic position
          posOp = iOp;
          break;
        }
        iRef += iOpLen;
      }
      if ((iConsumeType & 0b01) != 0U) {
        iQuery += iOpLen;
      }
    }
  }
  if ((bam_cigar_type (*posOp) & 0b01) != 0U) {
    // consumes query
    if (seqTarget[iQuery + (gPos_0ho - iRef)] == base) {
      return true;
    }
  }
  else if (
      (base == '-' || base == '.') &&
      (bam_cigar_op (*posOp) == BAM_CDEL ||
       bam_cigar_op (*posOp) == BAM_CREF_SKIP)
  ) {
    return true;
  }
  return false;
}

// FIXME: tests
// does `cigTarget` match `cigPattern`?
static bool cigcmp (
    const uint32_t* const cigTarget,
    const apb_cig_pattern_term_t* const cigPattern, size_t nOp
)
{
  for (size_t i = 0; i < nOp; ++i) {
    const uint32_t* tOp = &cigTarget[i];
    const apb_cig_pattern_term_t* pOp = &cigPattern[i];
    if (bam_cigar_oplen (*tOp) < pOp->lenMin ||
        bam_cigar_oplen (*tOp) > pOp->lenMax) {
      return false;
    }
    // BAM_C* op codes are 0-9. pOp->ops is a 16-bit
    // bitfield.
    if (((1 << bam_cigar_op (*tOp)) & pOp->opBits) == 0) {
      // `tOp` matches none of the set bits.
      return false;
    }
  }
  return true;
}

// is a genomic position `gPos_0ho` immediately followed by a cigar pattern
// matching `cigPattern`?
// FIXME: review/tests
bool apb_pos_followed_by (
    int64_t readGStart_0ho, const uint32_t* const cigTarget,
    size_t nTargetOp, int64_t gPos_0ho,
    const apb_cig_pattern_term_t* const cigPattern, size_t nPatternOp
)
{
  if (nPatternOp > nTargetOp) {
    return false;
  }
  if (gPos_0ho < readGStart_0ho) {
    return false;
  }
  if (readGStart_0ho + bam_cigar2rlen ((int)nTargetOp, cigTarget) <=
      gPos_0ho) {
    return false;
  }

  int64_t iRef = readGStart_0ho;
  for (size_t i = 0; i < nTargetOp && (nTargetOp - i) > nPatternOp; i++) {
    const uint32_t* iOp = &cigTarget[i];
    const int64_t iOpLen = bam_cigar_oplen (*iOp);
    const uint32_t iConsumeType = bam_cigar_type (*iOp);
    if ((iConsumeType & 0b10) != 0U) {
      // consumes ref
      if ((iRef + iOpLen - 1) == gPos_0ho) {
        // the last base in this op is our anchor.
        // Our pattern can be tested from the next op.
        return cigcmp (cigTarget + i + 1, cigPattern, nPatternOp);
      }
      iRef += iOpLen;
    }
  }
  return false;
}

// TODO:
// is `gPos_0ho` within a cigar operation matching `cigPatternOp`.
// bool apb_pos_within (
//     int64_t readGStart_0ho, const uint32_t* const cigTarget,
//     size_t nTargetOp, int64_t gPos_0ho,
//     const apb_cig_pattern_term_t* const cigPatternOp
// );
// bool cigar_contains_fuzzy (const uint32_t* const cigTarget, size_t nTargetOp, const apb_cig_pattern_term_t* const cigPattern, size_t nPatternOp);
// regex? levenshtein dist? both as separate fns?
// bool seq_contains_fuzzy (const unsigned char* seqTarget, size_t lTarget, const unsigned char* seqPattern, size_t lPattern);
// bool seq_contains_fuzzy_in_op (const unsigned char* seqTarget, size_t lTarget, const unsigned char* seqPattern, size_t lPattern, const op_bitfield_t* const inOp);
