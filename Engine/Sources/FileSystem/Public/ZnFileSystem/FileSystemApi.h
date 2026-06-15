#pragma once
#include <ZnCore/Misc/Api.h>

/**
* FileSystemモジュールの公開API注釈(UEの <MODULE>_API 相当)。CoreApi.h と同じ per-module 方式。
* Debug=DLL のとき export/import、モノリシック(Lib)では空に解決される。
*/
#if defined(ZEN_FILESYSTEM_DLL)
	#if defined(ZEN_FILESYSTEM_EXPORTS)
		#define ZNFILESYSTEM_API ZEN_API_EXPORT
	#else
		#define ZNFILESYSTEM_API ZEN_API_IMPORT
	#endif
#else
	#define ZNFILESYSTEM_API
#endif
