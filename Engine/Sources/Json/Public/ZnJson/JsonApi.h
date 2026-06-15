#pragma once

#include <ZnCore/Misc/Api.h>

// per-module方式: そのモジュールがDLL(ZEN_JSON_DLL)のときだけ export/import、
// それ以外(モノリシック/まだLib)は空。混在(一部DLL)でも安全。
#if defined(ZEN_JSON_DLL)
	#if defined(ZEN_JSON_EXPORTS)
		#define ZNJSON_API ZEN_API_EXPORT
	#else
		#define ZNJSON_API ZEN_API_IMPORT
	#endif
#else
	#define ZNJSON_API
#endif
