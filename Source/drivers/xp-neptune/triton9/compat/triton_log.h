/* SPDX-License-Identifier: MIT
 * Minimal triton_log.h shim for standalone XP build.
 */
#ifndef _TR9_COMPAT_TRITON_LOG_H
#define _TR9_COMPAT_TRITON_LOG_H

#ifndef TR_LOG
#define TR_LOG(...) ((void)0)
#endif

#ifndef _Static_assert
#define _Static_assert(expr, msg) C_ASSERT(expr)
#endif

#endif /* _TR9_COMPAT_TRITON_LOG_H */
