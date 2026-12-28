// The big host stack's entry (hle_bigstack.c dm_bigstack_enter) for host tests that link an HLE_FORCE_BIG function but not hle_bigstack.c: the stub HLE_FORCE_BIG generates
// puts the implementation's address in x16 and jumps here, and the test runs it on its own stack (as t_oe.c and t_pctl.c do). Include it in one translation unit of a test.
#pragma once
__asm__(".text\n.p2align 2\n.globl _dm_bigstack_enter\n_dm_bigstack_enter:\n    br x16\n");
