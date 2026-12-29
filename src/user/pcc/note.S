/* Compile with -DPCC_POLICY='"path/to/filter.psc"' and link the resulting
 * object into the main executable. The kernel reads PT_NOTE at exec time. */
#include "abi/pcc.h"

#ifndef PCC_POLICY
#error "define PCC_POLICY to the quoted path of a PSC certificate"
#endif

.section .note.opensillicon.psc,"a",@note
.balign 4
.long 2f - 1f
.long 4f - 3f
.long OS_PCC_NOTE_TYPE
1: .asciz OS_PCC_NOTE_NAME
2: .balign 4
3: .incbin PCC_POLICY
4: .balign 4

.section .note.GNU-stack,"",@progbits
