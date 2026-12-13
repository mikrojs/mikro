#pragma once

/* Warns when a caller drops the result: an owned JSValue (a leak) or a status
 * (an ignored error). For headers that C also includes; C++-only headers use
 * [[nodiscard]] directly. Before C23, C gets no attribute: GCC's
 * warn_unused_result cannot be silenced with a (void) cast. */
#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
#define MIK_NODISCARD [[nodiscard]]
#else
#define MIK_NODISCARD
#endif
