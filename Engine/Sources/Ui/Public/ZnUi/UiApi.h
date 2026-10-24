#pragma once
#include <ZnCore/Misc/Api.h>

// Uiモジュールの公開API注釈(per-module方式。CoreApi.h と同形)。
#if defined(ZEN_UI_DLL)
	#if defined(ZEN_UI_EXPORTS)
		#define ZNUI_API ZEN_API_EXPORT
	#else
		#define ZNUI_API ZEN_API_IMPORT
	#endif
#else
	#define ZNUI_API
#endif
