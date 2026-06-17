#pragma once

#ifndef ZEN_ENABLE_ASSERT
	// Asan は最適化ありだが、メモリエラー検出が目的なので assert も有効にする(より多くの不正を捕捉)。
	#if ZEN_BUILD_DEBUG || ZEN_BUILD_PROFILE || ZEN_BUILD_ASAN
		#define ZEN_ENABLE_ASSERT 1
	#else
		#define ZEN_ENABLE_ASSERT 0
	#endif
#endif

#if ZEN_MEMORY_BACKEND_SYSTEM && ZEN_MEMORY_BACKEND_MIMALLOC
	#error "Select exactly one Zen memory backend."
#endif

#if !ZEN_MEMORY_BACKEND_SYSTEM && !ZEN_MEMORY_BACKEND_MIMALLOC
	#define ZEN_MEMORY_BACKEND_SYSTEM 1
#endif
