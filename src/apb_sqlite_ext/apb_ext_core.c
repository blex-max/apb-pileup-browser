#include "apb_ext_core.h"

// FIXME: avoid include if possible
#include <htslib/sam.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>


#define APB_CMATCH 2
#define APB_CINS 4
#define APB_CDEL 8
#define APB_CREF_SKIP 16
#define APB_CSOFT_CLIP 32
#define APB_CHARD_CLIP 128
#define APB_CPAD 256
#define APB_CEQUAL 512
#define APB_CDIFF 1024

typedef struct cig_pattern_term_t {
  int lenMin;
  int lenMax;
  uint16_t matchOps;
} cig_pattern_term_t;

// Given a read genomic start, a cigar blob, a genomic position, and a cigar pattern,
// does the cigar blob contain the pattern at the given position?
// apb_op_at_res apb_op_at_impl (
//     int64_t readGStart_0ho, const uint32_t* const cigTarget,
//     size_t nTargetOp, int64_t atGPos_0ho,
//     const unsigned char* const cigPattern, size_t lPattern
// )
// {
//   // tokenise cigar
//   // worst-case malloc - every ch is a token
//   const unsigned char* o_patTok =
//       malloc (sizeof (unsigned char*) * lPattern);
//   size_t nPatTok = 0;
//   {
//     size_t i = 0;
//     while (i < lPattern) {
//       const unsigned char* ch = &cigPattern[i];
//       i++;
//     }
//   }


//   size_t nPatternOp = 0;
//   for (size_t i = 0; i < lPattern; i++) {
//     if (bam_cigar_table[cigPattern[i]] != -1) {
//       nPatternOp++;
//     }
//   }


//   cig_pattern_term_t* o_cigPatternTerms =
//       malloc (sizeof (uint32_t) * nPatternOp);
//   {
//     size_t iOp = 0;
//     int64_t opLen = -1;
//     for (size_t i = 0; i < lPattern; i++) {
//       const unsigned char ch = cigPattern[i];
//       const int8_t chOpCode = bam_cigar_table[ch];
//       if (chOpCode == -1) {
//         if (ch >= '0' && ch <= '9') {
//           opLen = ((opLen == -1) ? 0 : opLen * 10) + (ch - '0');
//         }
//         else {
//           // Not a number or an opcode
//           free (o_cigPatternTerms);
//           return APB_OP_BAD_PATTERN;
//         }
//       }
//       else {
//         if (opLen == -1) {
//           // TODO: what about op of any length pattern?
//           free (o_cigPatternTerms);
//           return APB_OP_BAD_PATTERN;
//         }
//         o_cigPatternTerms[iOp] = (uint32_t)bam_cigar_gen (opLen, chOpCode);
//         opLen = -1;
//         iOp++;
//       }
//     }
//     if (opLen != -1) {
//       // length with no op
//       free (o_cigPatternTerms);
//       return APB_OP_BAD_PATTERN;
//     }
//   }

//   if (atGPos_0ho < readGStart_0ho) {
//     free (o_cigPatternTerms);
//     return APB_OP_NO;
//   }
//   if (readGStart_0ho + bam_cigar2rlen ((int)nTargetOp, cigTarget) <=
//       atGPos_0ho) {
//     free (o_cigPatternTerms);
//     return APB_OP_NO;
//   }

//   size_t posOpI = SIZE_MAX;
//   {
//     int64_t iRef = readGStart_0ho;
//     for (size_t i = 0; i < nTargetOp; i++) {
//       const uint32_t* iOp = &cigTarget[i];
//       const int64_t iOpLen = bam_cigar_oplen (*iOp);
//       const uint32_t iConsumeType = bam_cigar_type (*iOp);
//       // FIXME: double check consumption bits
//       if ((iConsumeType & 0b10) != 0U) {
//         // consumes ref
//         if ((iRef + iOpLen) > atGPos_0ho) {
//           // iOp contains requested genomic position
//           posOpI = i;
//           break;
//         }
//         iRef += iOpLen;
//       }
//     }
//   }

//   if (posOpI == SIZE_MAX || nTargetOp - posOpI < nPatternOp) {
//     free (o_cigPatternTerms);
//     return APB_OP_NO;
//   }

//   const int matches = memcmp (
//                           cigTarget + posOpI, o_cigPatternTerms,
//                           nPatternOp * sizeof (uint32_t)
//                       ) == 0;
//   free (o_cigPatternTerms);
//   return (matches != 0) ? APB_OP_YES : APB_OP_NO;
// }


// here cig pattern is a SINGLE cigar operation.
// But can be like `D` or `3D` or ...
bool apb_base_at (
    int64_t readGStart_0ho, const uint32_t* const cigTarget,
    size_t nTargetOp, const unsigned char* seq, int64_t testGPos_0ho,
    unsigned char base
)
{
  if (testGPos_0ho < readGStart_0ho) {
    return false;
  }
  if (readGStart_0ho + bam_cigar2rlen ((int)nTargetOp, cigTarget) <=
      testGPos_0ho) {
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
        if ((iRef + iOpLen) > testGPos_0ho) {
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
    if (seq[iQuery + (testGPos_0ho - iRef)] == base) {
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
