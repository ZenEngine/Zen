#pragma once
#include <ZnCore/Misc/Api.h>

// Camera モジュールの公開API注釈(per-module方式。PhysicsIntegrationApi.h と同形)。
#if defined(ZEN_CAMERA_DLL)
	#if defined(ZEN_CAMERA_EXPORTS)
		#define ZNCAMERA_API ZEN_API_EXPORT
	#else
		#define ZNCAMERA_API ZEN_API_IMPORT
	#endif
#else
	#define ZNCAMERA_API
#endif
