#pragma once
#include <ZnCore/Misc/Api.h>

// Engineモジュールの公開API注釈(per-module方式。CoreApi.h と同形)。
#if defined(ZEN_ENGINE_DLL)
	#if defined(ZEN_ENGINE_EXPORTS)
		#define ZNENGINE_API ZEN_API_EXPORT
	#else
		#define ZNENGINE_API ZEN_API_IMPORT
	#endif
#else
	#define ZNENGINE_API
#endif
