#pragma once
#include <ZnCore/Misc/Api.h>

// Rhiモジュールの公開API注釈(per-module方式。CoreApi.h と同形)。
#if defined(ZEN_RHI_DLL)
	#if defined(ZEN_RHI_EXPORTS)
		#define ZNRHI_API ZEN_API_EXPORT
	#else
		#define ZNRHI_API ZEN_API_IMPORT
	#endif
#else
	#define ZNRHI_API
#endif
