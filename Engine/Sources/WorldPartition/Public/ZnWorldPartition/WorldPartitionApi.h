#pragma once
#include <ZnCore/Misc/Api.h>

// WorldPartition モジュールの公開 API 注釈(per-module 方式。NavigationIntegrationApi.h と同形)。
#if defined(ZEN_WORLDPARTITION_DLL)
	#if defined(ZEN_WORLDPARTITION_EXPORTS)
		#define ZNWORLDPARTITION_API ZEN_API_EXPORT
	#else
		#define ZNWORLDPARTITION_API ZEN_API_IMPORT
	#endif
#else
	#define ZNWORLDPARTITION_API
#endif
