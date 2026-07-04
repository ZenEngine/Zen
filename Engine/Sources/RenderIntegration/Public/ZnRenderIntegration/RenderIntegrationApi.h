#pragma once
#include <ZnCore/Misc/Api.h>

// RenderIntegration モジュールの公開API注釈(per-module方式。EngineApi.h と同形)。
#if defined(ZEN_RENDERINTEGRATION_DLL)
	#if defined(ZEN_RENDERINTEGRATION_EXPORTS)
		#define ZNRENDERINTEGRATION_API ZEN_API_EXPORT
	#else
		#define ZNRENDERINTEGRATION_API ZEN_API_IMPORT
	#endif
#else
	#define ZNRENDERINTEGRATION_API
#endif
