#pragma once
#include <ZnCore/Misc/Api.h>

// AppCoreモジュールの公開API注釈(per-module方式。CoreApi.h と同形)。
#if defined(ZEN_APPCORE_DLL)
	#if defined(ZEN_APPCORE_EXPORTS)
		#define ZNAPPCORE_API ZEN_API_EXPORT
	#else
		#define ZNAPPCORE_API ZEN_API_IMPORT
	#endif
#else
	#define ZNAPPCORE_API
#endif
