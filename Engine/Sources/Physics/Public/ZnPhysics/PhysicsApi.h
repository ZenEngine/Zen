#pragma once
#include <ZnCore/Misc/Api.h>

// Physicsモジュールの公開API注釈(per-module方式。RendererApi.h と同形)。
// Debug=DLL / 非Debug=モノリシックLib は CommonProject(ModuleApiName)が決める。
#if defined(ZEN_PHYSICS_DLL)
	#if defined(ZEN_PHYSICS_EXPORTS)
		#define ZNPHYSICS_API ZEN_API_EXPORT
	#else
		#define ZNPHYSICS_API ZEN_API_IMPORT
	#endif
#else
	#define ZNPHYSICS_API
#endif
