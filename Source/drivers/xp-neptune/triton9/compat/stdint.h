/* SPDX-License-Identifier: MIT
 * Minimal <stdint.h> shim for WDK 7.1 (MSVC 15.00), which lacks it.
 */
#ifndef _TR9_COMPAT_STDINT_H
#define _TR9_COMPAT_STDINT_H

typedef signed __int8      int8_t;
typedef unsigned __int8    uint8_t;
typedef signed __int16     int16_t;
typedef unsigned __int16   uint16_t;
typedef signed __int32     int32_t;
typedef unsigned __int32   uint32_t;
typedef signed __int64     int64_t;
typedef unsigned __int64   uint64_t;

#ifdef _WIN64
typedef signed __int64     intptr_t;
typedef unsigned __int64   uintptr_t;
#else
typedef signed __int32     intptr_t;
typedef unsigned __int32   uintptr_t;
#endif

#ifndef INT32_MAX
#define INT32_MAX   2147483647i32
#endif
#ifndef UINT32_MAX
#define UINT32_MAX  0xFFFFFFFFui32
#endif
#ifndef UINT64_MAX
#define UINT64_MAX  0xFFFFFFFFFFFFFFFFui64
#endif

#endif /* _TR9_COMPAT_STDINT_H */
