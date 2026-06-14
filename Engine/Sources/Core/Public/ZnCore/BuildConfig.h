#pragma once

#ifndef ZEN_ENABLE_ASSERT
	#if ZEN_BUILD_DEBUG || ZEN_BUILD_PROFILE
		#define ZEN_ENABLE_ASSERT 1
	#else
		#define ZEN_ENABLE_ASSERT 0
	#endif
#endif
