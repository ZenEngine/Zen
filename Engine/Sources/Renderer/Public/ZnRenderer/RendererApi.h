#pragma once
#include <ZnCore/Misc/Api.h>

// Rendererモジュールの公開API注釈(per-module方式。RenderCoreApi.h と同形)。
// Debug=DLL / 非Debug=モノリシックLib は CommonProject(ModuleApiName)が決める。
#if defined(ZEN_RENDERER_DLL)
	#if defined(ZEN_RENDERER_EXPORTS)
		#define ZNRENDERER_API ZEN_API_EXPORT
	#else
		#define ZNRENDERER_API ZEN_API_IMPORT
	#endif
#else
	#define ZNRENDERER_API
#endif
