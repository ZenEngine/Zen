#pragma once
#include <ZnCore/Misc/Api.h>

// RenderCoreモジュールの公開API注釈(per-module方式。CoreApi.h と同形)。
#if defined(ZEN_RENDERCORE_DLL)
	#if defined(ZEN_RENDERCORE_EXPORTS)
		#define ZNRENDERCORE_API ZEN_API_EXPORT
	#else
		#define ZNRENDERCORE_API ZEN_API_IMPORT
	#endif
#else
	#define ZNRENDERCORE_API
#endif
