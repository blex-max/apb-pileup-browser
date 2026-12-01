// clang-format off
#include "sqlite3ext.h"
SQLITE_EXTENSION_INIT1
#include "apb_ext.h"
#include "apb_ext_core.h"

#include <htslib/sam.h>

#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
// clang-format on

#define S3_TRUE 1
#define S3_FALSE 0

void apb_base_at_sqlite (
    sqlite3_context* ctx, int argc, sqlite3_value** argv
)
{
  if (argc != 5) {
    sqlite3_result_error (
        ctx, "apb_base_at: incorrect number of arguments, expected 5", -1
    );
    return;
  }

  switch (sqlite3_value_numeric_type (argv[0])) {
  case SQLITE_NULL:
    sqlite3_result_null (ctx);
    return;
  case SQLITE_INTEGER:
    break;
  default:
    sqlite3_result_error (
        ctx, "apb_base_at: read start (arg 1) must be an integer", -1
    );
    return;
  }
  const sqlite3_int64 readGStart_1c = sqlite3_value_int64 (argv[0]);
  if (readGStart_1c < 1) {
    sqlite3_result_error (
        ctx, "apb_base_at: read start must be 1-indexed", -1
    );
    return;
  }
  const sqlite3_int64 readGStart_0ho = readGStart_1c - 1;

  const int lCig = sqlite3_value_bytes (argv[1]);
  uint32_t* br_cig;
  unsigned long nCigOp = 0;
  switch (sqlite3_value_type (argv[1])) {
  case SQLITE_NULL:
    sqlite3_result_null (ctx);
    return;
  case SQLITE_BLOB:
    br_cig = (uint32_t*)sqlite3_value_blob (argv[1]);
    nCigOp = (unsigned long)lCig / sizeof (uint32_t);
    break;
  case SQLITE_TEXT:
    if (sam_parse_cigar (
            (const char*)sqlite3_value_text (argv[1]), NULL, &br_cig,
            &nCigOp
        ) != -1) {
      break;
    }
    sqlite3_result_error (
        ctx, "apb_base_at: error parsing cigar string provided to arg 2",
        -1
    );
  default:
    sqlite3_result_error (
        ctx, "apb_base_at: cigar (arg 2) must be a blob or text", -1
    );
    return;
  }


  switch (sqlite3_value_type (argv[2])) {
  case SQLITE_NULL:
    sqlite3_result_null (ctx);
    return;
  case SQLITE_TEXT:
    break;
  default:
    sqlite3_result_error (
        ctx, "apb_base_at: seq (arg 3) must be text", -1
    );
    return;
  }
  const unsigned char* br_seq = sqlite3_value_text (argv[2]);

  switch (sqlite3_value_numeric_type (argv[3])) {
  case SQLITE_NULL:
    sqlite3_result_null (ctx);
    return;
  case SQLITE_INTEGER:
    break;
  default:
    sqlite3_result_error (
        ctx, "apb_base_at: test position (arg 4) must be an integer", -1
    );
    return;
  }

  const sqlite3_int64 testGPos_1c = sqlite3_value_int64 (argv[3]);
  if (testGPos_1c < 1) {
    sqlite3_result_error (
        ctx, "apb_base_at: test position must be 1-indexed", -1
    );
    return;
  }
  const sqlite3_int64 testGPos_0ho = testGPos_1c - 1;

  switch (sqlite3_value_type (argv[4])) {
  case SQLITE_NULL:
    sqlite3_result_null (ctx);
    return;
  case SQLITE_TEXT:
    break;
  default:
    sqlite3_result_error (
        ctx, "apb_base_at: base (arg 5) must be text", -1
    );
    return;
  }
  if (sqlite3_value_bytes (argv[4]) != 1) {
    sqlite3_result_error (
        ctx, "apb_base_at: base must be a single character", -1
    );
    return;
  }
  const unsigned char base = *sqlite3_value_text (argv[4]);

  // FIXME: accept multiple chars for base and match any char, and allow !X for not base
  sqlite3_result_int (
      ctx, apb_base_at (
               readGStart_0ho, br_cig, nCigOp, br_seq, testGPos_0ho, base
           )
  );
}

// TODO: indel_at.
// Multiple simple functions are better than one elegant but edge-case-filled
// single function

// sqlite3 wrapper for apb_op_at_impl
// void apb_op_at (sqlite3_context* ctx, int argc, sqlite3_value** argv)
// {
//   if (argc != 4) {
//     sqlite3_result_error (
//         ctx, "apb_op_at: incorrect number of arguments, expected 4", -1
//     );
//   }

//   switch (sqlite3_value_numeric_type (argv[0])) {
//   case SQLITE_NULL:
//     sqlite3_result_null (ctx);
//     return;
//   case SQLITE_INTEGER:
//     break;
//   default:
//     sqlite3_result_error (ctx, "apb_op_at: read start (arg 1) must be an integer", -1);
//     return;
//   }
//   const sqlite3_int64 readGStart_0ho = sqlite3_value_int64 (argv[0]) - 1;

//   switch (sqlite3_value_type (argv[1])) {
//   case SQLITE_NULL:
//     sqlite3_result_null (ctx);
//     return;
//   case SQLITE_BLOB:
//     break;
//   case SQLITE_TEXT:
//     // FIXME: accept and translate to blob?
//   default:
//     sqlite3_result_error (ctx, "apb_op_at: cigar (arg 2) must be a blob", -1);
//     return;
//   }
//   const uint32_t* br_cig = (uint32_t*)sqlite3_value_blob (argv[1]);
//   unsigned long nCigOp =
//       (unsigned long)sqlite3_value_bytes (argv[1]) / sizeof (uint32_t);

//   switch (sqlite3_value_numeric_type (argv[2])) {
//   case SQLITE_NULL:
//     sqlite3_result_null (ctx);
//     return;
//   case SQLITE_INTEGER:
//     break;
//   default:
//     sqlite3_result_error (ctx, "apb_op_at: test position (arg 3) must be an integer", -1);
//     return;
//   }
//   const sqlite3_int64 atGPos_0ho = sqlite3_value_int64 (argv[2]) - 1;


//   switch (sqlite3_value_type (argv[3])) {
//   case SQLITE_NULL:
//     sqlite3_result_null (ctx);
//     return;
//   case SQLITE_TEXT:
//     break;
//   default:
//     sqlite3_result_error (ctx, "apb_op_at: cigar pattern (arg 4) must be text", -1);
//   }
//   const unsigned char* br_cigPattern_str = sqlite3_value_text (argv[3]);
//   const size_t lCigPattern = (size_t)sqlite3_value_bytes (argv[3]);

//   // TODO: convert cigar string with sam_parse_cigar?

//   switch (apb_op_at_impl (
//       readGStart_0ho, br_cig, nCigOp, atGPos_0ho, br_cigPattern_str,
//       lCigPattern
//   )) {
//   case APB_OP_YES:
//     sqlite3_result_int (ctx, S3_TRUE);
//     return;
//   case APB_OP_NO:
//     sqlite3_result_int (ctx, S3_FALSE);
//     return;
//   case APB_OP_BAD_PATTERN:
//     sqlite3_result_error (ctx, "malformed cigar", -1);
//     return;
//   }
// }


// // Given a cigar blob, a sequence string, and a read
// // start, check if an alignment feature as defined
// // by cigar operation/s and a sequence motif
// // appear at a particular genomic position in the read.
// // signature:
// // `apb_feature_at(start, cigar, seq, gpos, cigar_pattern, seq_pattern)`
// // Returns 1/True on finding, otherwise 0/False
// void apb_feature_at (sqlite3_context* ctx, int argc, sqlite3_value** argv)
// {
//   assert (argc == 6);
//   // FIXME: type check inputs
//   const sqlite3_int64 readGStart_0ho = sqlite3_value_int64 (argv[0]) - 1;

//   const uint32_t* br_cig = (uint32_t*)sqlite3_value_blob (argv[1]);
//   unsigned long lCig =
//       (unsigned long)sqlite3_value_bytes (argv[1]) / sizeof (uint32_t);

//   const unsigned char* br_seq = sqlite3_value_text (argv[2]);
//   int lSeq = sqlite3_value_bytes (argv[2]);

//   const sqlite3_int64 atGPos_0ho = sqlite3_value_int64 (argv[3]) - 1;

//   const unsigned char* br_cigPattern = sqlite3_value_text (argv[4]);
//   int lCigPattern = sqlite3_value_bytes (argv[4]);

//   const unsigned char* br_seqPattern = sqlite3_value_text (argv[5]);
//   int lSeqPattern = sqlite3_value_bytes (argv[5]);

//   if (br_cig == NULL) {
//     sqlite3_result_null (ctx);
//   }

//   if (atGPos_0ho < readGStart_0ho) {
//     sqlite3_result_int64 (ctx, S3_FALSE);
//   }
//   if (readGStart_0ho + bam_cigar2rlen (lCig, br_cig) <= atGPos_0ho) {
//     sqlite3_result_int64 (ctx, S3_FALSE);
//   }
//   // FIXME: first, parse cigar motif


//   // FIXME: what about insertions?
//   const uint32_t* targetOp = NULL;
//   int64_t targetOpQStart = 0;
//   int64_t targetOpGStart = 0;
//   int64_t iQuery = 0;
//   int64_t iRef = 0;
//   for (size_t i = 0; i < lCig; i++) {
//     const uint32_t* iOp = &br_cig[i];
//     const int64_t iOpLen = bam_cigar_oplen (*iOp);
//     const uint32_t iConsumeType = bam_cigar_type (*iOp);
//     // FIXME: double check consumption bits
//     if ((iConsumeType & 0b10) != 0U) {
//       // consumes ref
//       if ((iRef + iOpLen) >= atGPos_0ho) {
//         // iOp contains requested genomic position
//         targetOp = iOp;
//         targetOpQStart = iQuery;
//         targetOpGStart = iRef;
//         break;
//       }
//       iRef += iOpLen;
//     }
//     if ((iConsumeType & 0b01) != 0U) {
//       // consumes query
//       iQuery += iOpLen;
//     }
//   }

//   if (br_seqPattern != NULL && br_cigPattern != NULL) {
//     // then we're doing an alignment event match
//   }
//   else if (br_seqPattern != NULL) {
//     // then we're doing a string search on seq,
//     // and can fall back to sqlite3's instr
//     if (br_seq == NULL) {
//       sqlite3_result_null (ctx);
//     }
//     if (lSeqPattern == 0) {
//       // 0-len search motif always matches
//       sqlite3_result_int (ctx, S3_TRUE);
//     }
//     // else match on seq
//   }
//   else if (br_cigPattern != NULL) {
//     // then we're doing a string search on cigar,
//     // and can fall back to sqlite3's instr
//     if (br_cig == NULL) {
//       sqlite3_result_null (ctx);
//     }
//     if (lSeqPattern == 0) {
//       // 0-len search motif always matches
//       sqlite3_result_int (ctx, S3_TRUE);
//     }
//     // else match on cigar
//     // TODO: do I want the cigar string to search, or do I want to convert the motif text?
//     // I think the latter!
//   }
// }

// returns 1 if true, else 0
// void apb_contains_feature (
//     sqlite3_context* ctx, int argc, sqlite3_value** argv
// )
// {
//   // (void*)ctx
//   /*
//      expected arguments are record cigar (blob), record seq (text), cigar motif (text), seq motif (text).
//      At least one pair of cigar + cigar motif OR seq + seq motif must both not be NULL.
//      NULL expresses optionality for other combinations.
//   */
//   // TODO: first, basic exact matching
//   // FIXME: type check inputs?
//   assert (argc == 4);
//   const uint32_t* br_cig = (uint32_t*)sqlite3_value_blob (argv[0]);
//   unsigned long lCig =
//       (unsigned long)sqlite3_value_bytes (argv[0]) / sizeof (uint32_t);

//   const unsigned char* br_seq = sqlite3_value_text (argv[1]);
//   unsigned long lSeq = sqlite3_value_bytes (argv[1]);

//   const unsigned char* br_cigMotif = sqlite3_value_text (argv[2]);
//   unsigned long lCigMotif = sqlite3_value_bytes (argv[2]);

//   const unsigned char* br_seqMotif = sqlite3_value_text (argv[3]);
//   unsigned long lSeqMotif = sqlite3_value_bytes (argv[3]);

//   if (br_seq == NULL && br_cig == NULL) {
//     sqlite3_result_null (ctx);
//   }

//   if (br_seqMotif != NULL && br_cigMotif != NULL) {
//     // then we're doing an alignment event match
//   }
//   else if (br_seqMotif != NULL) {
//     // then we're doing a string search on seq,
//     // and can fall back to sqlite3's instr
//     if (br_seq == NULL) {
//       sqlite3_result_null (ctx);
//     }
//     if (lSeqMotif == 0) {
//       // 0-len search motif always matches
//       sqlite3_result_int (ctx, S3_TRUE);
//     }
//     // else match on seq
//   }
//   else if (br_cigMotif != NULL) {
//     // then we're doing a string search on cigar,
//     // and can fall back to sqlite3's instr
//     if (br_cig == NULL) {
//       sqlite3_result_null (ctx);
//     }
//     if (lSeqMotif == 0) {
//       // 0-len search motif always matches
//       sqlite3_result_int (ctx, S3_TRUE);
//     }
//     // else match on cigar
//     // TODO: do I want the cigar string to search, or do I want to convert the motif text?
//     // I think the latter!
//   }
// }


#ifdef _WIN32
__declspec (dllexport)
#endif
/* NOTE: entrypoint name must be sqlite3_<libname>_init where <libname>
** corresponds to the shared library .so name as follows:  Copy every
** ASCII alphabetic character from the filename after the last "/" through
** the next following ".", converting each character to lowercase, and
** discarding the first three characters if they are "lib".
*/
int sqlite3_apbext_init (
    sqlite3* db, char** pzErrMsg, const sqlite3_api_routines* pApi
)
{
  int rc = SQLITE_OK;
  SQLITE_EXTENSION_INIT2 (pApi);
  (void)pzErrMsg;
  // sqlite3_create_function (
  //     db, "apb_op_at", 4,
  //     SQLITE_DIRECTONLY | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS |
  //         SQLITE_UTF8,
  //     NULL, apb_op_at, NULL, NULL
  // );
  sqlite3_create_function (
      db, "base_at", 5,
      SQLITE_DIRECTONLY | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS |
          SQLITE_UTF8,
      NULL, apb_base_at_sqlite, NULL, NULL
  );
  return rc;
}
