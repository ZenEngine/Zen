#pragma once
#include <ZnCore/Misc/Api.h>

// WorldPartitionCook モジュールの公開 API 注釈(per-module 方式)。
#if defined(ZEN_WORLDPARTITIONCOOK_DLL)
	#if defined(ZEN_WORLDPARTITIONCOOK_EXPORTS)
		#define ZNWORLDPARTITIONCOOK_API ZEN_API_EXPORT
	#else
		#define ZNWORLDPARTITIONCOOK_API ZEN_API_IMPORT
	#endif
#else
	#define ZNWORLDPARTITIONCOOK_API
#endif
