#pragma once
#include <ZnCore/Misc/Api.h>

// PhysicsIntegrationモジュールの公開API注釈(per-module方式。RenderIntegrationApi.h と同形)。
#if defined(ZEN_PHYSICSINTEGRATION_DLL)
	#if defined(ZEN_PHYSICSINTEGRATION_EXPORTS)
		#define ZNPHYSICSINTEGRATION_API ZEN_API_EXPORT
	#else
		#define ZNPHYSICSINTEGRATION_API ZEN_API_IMPORT
	#endif
#else
	#define ZNPHYSICSINTEGRATION_API
#endif
