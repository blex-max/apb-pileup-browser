#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { APB_OP_NO, APB_OP_YES, APB_OP_BAD_PATTERN } apb_op_at_res;

// apb_op_at_res apb_op_at_impl (
//     int64_t readGStart_0ho, const uint32_t* cigTarget, size_t nTargetOp,
//     int64_t atGPos_0ho, const unsigned char* cigPattern, size_t lPattern
// );

bool apb_base_at (
    int64_t readGStart_0ho, const uint32_t* const cigTarget,
    size_t nTargetOp, const unsigned char* seq, int64_t testGPos_0ho,
    unsigned char base
);


#ifdef __cplusplus
}
#endif
