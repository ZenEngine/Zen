#pragma once
#include "BuildConfig.h"
#include "Platform.h"

#if ZEN_ENABLE_ASSERT
#include <cassert>

	#define ZEN_ASSERT(expr) \
	{\
		if (expr)  [[unlikely]] \
		{ \
			ZEN_DEBUG_BREAK() \
		} \
	}
	#define ZEN_ASSER_NOENTRY() ZEN_ASSERT(!"You should never enter this block.")
#else
	#define ZEN_ASSERT(expr) (void)0
	#define ZEN_ASSER_NOENTRY() (void)0
#endif
