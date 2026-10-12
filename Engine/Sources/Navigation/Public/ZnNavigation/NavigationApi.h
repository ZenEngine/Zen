#pragma once
#include <ZnCore/Misc/Api.h>

// Navigation モジュールの公開 API 注釈(per-module 方式。PhysicsApi.h と同形)。
// Debug=DLL / 非Debug=モノリシックLib は CommonProject(ModuleApiName)が決める。
#if defined(ZEN_NAVIGATION_DLL)
	#if defined(ZEN_NAVIGATION_EXPORTS)
		#define ZNNAVIGATION_API ZEN_API_EXPORT
	#else
		#define ZNNAVIGATION_API ZEN_API_IMPORT
	#endif
#else
	#define ZNNAVIGATION_API
#endif
