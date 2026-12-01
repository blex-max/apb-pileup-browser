#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// If extant, does the base in `seq` aligned to `gPos_0ho`
// match `base`? Passing `.` or `-` to `base indicates` a
// deletion.
bool apb_base_at (
    int64_t readGStart_0ho, const uint32_t* const cigTarget,
    size_t nTargetOp, const unsigned char* seq, int64_t gPos_0ho,
    unsigned char base
);


#ifdef __cplusplus
}
#endif
