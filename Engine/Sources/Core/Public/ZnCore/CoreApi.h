#pragma once
#include <ZnCore/Misc/Api.h>

/**
* Coreモジュールの公開API注釈(UEの CORE_API 相当)。他モジュールはこれを真似て各自の <MODULE>_API を定義する。
*
* 使い方(DLLモジュール対応を有効化したとき):
*     class ZNCORE_API SomeType { ... };
*     ZNCORE_API void SomeFreeFunction();
* モノリシック(既定)では ZNCORE_API は空に解決されるので、付けても無影響。今はまだ付けていない。
*
* ビルド側: Coreを **DLLとしてコンパイルするとき**だけ `ZEN_CORE_EXPORTS` を Defines に足す(dllexport側)。
* それ以外(他モジュールからの利用、モノリシック)では import か空。
*/
#if defined(ZEN_CORE_DLL)
	#if defined(ZEN_CORE_EXPORTS)
		#define ZNCORE_API ZEN_API_EXPORT
	#else
		#define ZNCORE_API ZEN_API_IMPORT
	#endif
#else
	// モノリシック(Lib)ビルド、またはCoreがまだDLL化されていない: 空。
	#define ZNCORE_API
#endif
