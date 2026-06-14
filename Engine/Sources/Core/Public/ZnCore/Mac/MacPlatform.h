#pragma once

#define ZEN_FORCEINLINE inline __attribute__ ((always_inline))
#define ZEN_NOINLINE __attribute__((noinline))

#define ZEN_DLLEXPORT __attribute__((visibility("default")))
#define ZEN_DLLIMPORT __attribute__((visibility("default")))
