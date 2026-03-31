#pragma once
#include "BuildConfig.h"

#include "PreprocessorHelper.h"
#include ZEN_MAKE_PLATFORM_HEADER_PATH(ZnMinimalCore, Platform.h)

#ifndef ZEN_ASSUME
	#if defined(__clang__)
		#define ZEN_ASSUME(x) __builtin_assume(x)
	#elif defined(_MSC_VER)
		#define ZEN_ASSUME(x) __assume(x)
	#else
		#define ZEN_ASSUME(x)
	#endif
#endif

#if defined(__clang__)
	#define ZEN_COMPILER_CLANG
#elif defined(__GNUC__)
    #define ZEN_COMPILER_GCC
#elif defined(_MSC_VER)
    #define ZEN_COMPILER_MSVC
#else
    #error Unsupported compiler.
#endif

#ifndef ZEN_DLLEXPORT
	#define ZEN_DLLEXPORT
	#define ZEN_DLLIMPORT
#endif