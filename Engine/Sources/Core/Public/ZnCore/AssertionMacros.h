#pragma once
#include "BuildConfig.h"
#include <ZnCore/Hal/Platform.h>

#if ZEN_ENABLE_ASSERT
#include <cassert>

	#define ZEN_ASSERT(expr) assert(expr)
	#define ZEN_ASSERT_NOENTRY() ZEN_ASSERT(!"You should never enter this block.")
	#define ZEN_EXPECTS(expr) assert(expr)
    // @TODO
	#define ZEN_EXPECTS_MSG(expr, format,  ...) (void)0
#else
	#define ZEN_ASSERT(expr) (void)0
	#define ZEN_ASSERT_NOENTRY() (void)0
	#define ZEN_EXPECTS(expr) (void)0
	#define ZEN_EXPECTS_MSG(expr, format,  ...) (void)0
#endif
