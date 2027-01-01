/* SPDX-License-Identifier: MIT
 * Host workaround flag definitions for standalone XP build (matched to
 * virglrenderer's npt_library.h).
 */
#ifndef _TR9_COMPAT_NPT_WORKAROUND_H
#define _TR9_COMPAT_NPT_WORKAROUND_H

#include "stdint.h"

#define NPT_WA_WIDEN_SCALAR_VS_INPUT_MASK        (1u << 0)
#define NPT_WA_TYPE_VS_INPUT_FROM_VERTEX_FORMAT  (1u << 1)
#define NPT_WA_LINEARIZE_NOPERSPECTIVE_PS_INPUT  (1u << 2)
#define NPT_WA_SYNTHESIZE_IO_SIGNATURE_FROM_SHDR (1u << 3)
#define NPT_WA_FLAGS_PRESENT                     (1u << 31)

#ifdef __cplusplus
extern "C" {
#endif

uint32_t npt_host_workaround_flags(void);
void     npt_set_host_workaround_flags(uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif /* _TR9_COMPAT_NPT_WORKAROUND_H */
