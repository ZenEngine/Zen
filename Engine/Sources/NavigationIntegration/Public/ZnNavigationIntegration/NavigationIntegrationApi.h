#pragma once
#include <ZnCore/Misc/Api.h>

// NavigationIntegration モジュールの公開 API 注釈(per-module 方式。PhysicsIntegrationApi.h と同形)。
#if defined(ZEN_NAVIGATIONINTEGRATION_DLL)
	#if defined(ZEN_NAVIGATIONINTEGRATION_EXPORTS)
		#define ZNNAVIGATIONINTEGRATION_API ZEN_API_EXPORT
	#else
		#define ZNNAVIGATIONINTEGRATION_API ZEN_API_IMPORT
	#endif
#else
	#define ZNNAVIGATIONINTEGRATION_API
#endif
