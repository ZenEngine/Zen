#pragma once

#ifndef ZEN_ENABLE_ASSERT
	#if ZEN_BUILD_DEBUG || ZEN_BUILD_PROFILE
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
