#pragma once
#include <ZnCore/Misc/Api.h>

// UiCoreモジュールの公開API注釈(パターンは ZnCore/CoreApi.h 参照)。
#if defined(ZEN_UICORE_DLL)
	#if defined(ZEN_UICORE_EXPORTS)
		#define ZNUICORE_API ZEN_API_EXPORT
	#else
		#define ZNUICORE_API ZEN_API_IMPORT
	#endif
#else
	// モノリシック(Lib)ビルド: 空。
	#define ZNUICORE_API
#endif
