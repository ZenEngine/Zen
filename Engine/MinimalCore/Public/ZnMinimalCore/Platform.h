#pragma once
#include "BuildConfig.h"

#include "PreprocessorHelper.h"
#include ZEN_MAKE_PLATFORM_HEADER_PATH(ZnMinimalCore, Platform.h)

#if (defined(_M_X64) || defined(__amd64__) || defined(__x86_64__))
	#define ZEN_TARGET_CPU_ARCH_X64 1
#endif

#if (defined(_M_ARM64) ||defined(__aarch64__))
	#define ZEN_TARGET_CPU_ARCH_ARM64 1
#endif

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