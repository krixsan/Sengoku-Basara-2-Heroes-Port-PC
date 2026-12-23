#ifndef PS2_INLINE_H
#define PS2_INLINE_H

#if defined(_MSC_VER)
#define PS2_FORCEINLINE __forceinline
#define PS2_NOINLINE __declspec(noinline)
#else
#define PS2_FORCEINLINE inline __attribute__((always_inline))
#define PS2_NOINLINE __attribute__((noinline))
#endif

#endif // PS2_INLINE_H
