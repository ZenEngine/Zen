#pragma once

/**
* モジュール公開シンボルのエクスポート/インポート注釈の基盤(UEの `<MODULE>_API` 相当)。
*
* 設計(UE方式):
* - 各モジュールは自分の API マクロ(例: ZNCORE_API)を持ち、公開する class/関数に付ける。
* - そのモジュールを **DLLとしてビルドするTU**では dllexport、**他モジュールから使うTU**では dllimport、
*   **モノリシック(静的)ビルド**では空、に解決される。
* - 切替は2つの定義で行う:
*     ZEN_MONOLITHIC      … 1ならモノリシック(API注釈は空)。既定1。
*     ZEN_<MODULE>_EXPORTS … そのモジュールをDLLとしてコンパイル中にビルドが定義する(dllexport側)。
*
* まだ実コードには <MODULE>_API を付けていない(モノリシックでは空なので、後で付けても無影響)。
* DLLモジュール対応([[ModuleManager]])を有効化する段で各公開シンボルに付与する。
*/

// 既定はモノリシック。DLLモジュール構成にするビルドが ZEN_MONOLITHIC=0 を定義する。
#ifndef ZEN_MONOLITHIC
#define ZEN_MONOLITHIC 1
#endif

#if ZEN_MONOLITHIC
	#define ZEN_API_EXPORT
	#define ZEN_API_IMPORT
#elif defined(_WIN32)
	#define ZEN_API_EXPORT __declspec(dllexport)
	#define ZEN_API_IMPORT __declspec(dllimport)
#else
	#define ZEN_API_EXPORT __attribute__((visibility("default")))
	#define ZEN_API_IMPORT
#endif

// 各モジュールは自分のAPIヘッダで以下の形を手書きする(UEの生成 Definitions.<Module>.h 相当)。
// 例: ZnCore/CoreApi.h
//     #include <ZnCore/Misc/Api.h>
//     #if defined(ZEN_CORE_EXPORTS)
//         #define ZNCORE_API ZEN_API_EXPORT
//     #else
//         #define ZNCORE_API ZEN_API_IMPORT
//     #endif
// モノリシック(既定)では EXPORT/IMPORT とも空なので ZNCORE_API も空に解決される。
