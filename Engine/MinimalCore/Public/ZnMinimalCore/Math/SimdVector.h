#pragma once

#if defined(ZEN_SIMD_SSE)
#include "SimdVectorSse.h"
#elif defined(ZEN_SIMD_NEON)
#include "SimdVectorNeon.h"
#endif