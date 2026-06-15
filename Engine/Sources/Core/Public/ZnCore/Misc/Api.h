#pragma once

/**
* モジュール公開シンボルのエクスポート/インポート注釈の基盤(UEの `<MODULE>_API` 相当)。
*
* 設計(UE方式):
* - 各モジュールは自分の API マクロ(例: ZNCORE_API)を持ち、公開する class/関数に付ける。
* - そのモジュールを **DLLとしてビルドするTU**では dllexport、**他モジュールから使うTU**では dllimport、
*   **モノリシック(静的)ビルド**では空、に解決される。
* - 切替は per-module の2定義で行う(混在=一部DLLでも安全):
*     ZEN_<MODULE>_DLL     … そのモジュールがDLLのとき、自分+全依存側に伝播(ExportDefines)。
*     ZEN_<MODULE>_EXPORTS … そのモジュール自身をDLLとしてコンパイル中にだけ定義(dllexport側)。
*
* まだ実コードには <MODULE>_API を付けていない(モノリシックでは空なので、後で付けても無影響)。
* DLLモジュール対応([[ModuleManager]])を有効化する段で各公開シンボルに付与する。
*/

// 全体がモノリシック(Lib)かどうかの既定フラグ。モジュラー(DLL)ビルドにする構成が 0 を定義する。
// 注: <MODULE>_API の export/import 判定は per-module の ZEN_<MODULE>_DLL で行う(このフラグとは独立)。
//     このフラグは ZEN_IMPLEMENT_MODULE 等の「静的登録 vs DLLエントリ」分岐(#if ZEN_MONOLITHIC)に使う。
#ifndef ZEN_MONOLITHIC
#define ZEN_MONOLITHIC 1
#endif

// エクスポート/インポートのプリミティブ。判定は各モジュールの <MODULE>_API ヘッダが per-module で行う。
#if defined(_WIN32)
	#define ZEN_API_EXPORT __declspec(dllexport)
	#define ZEN_API_IMPORT __declspec(dllimport)
#else
	#define ZEN_API_EXPORT __attribute__((visibility("default")))
	#define ZEN_API_IMPORT
#endif

// 各モジュールは自分のAPIヘッダで以下の形(per-module)を手書きする(UEの生成 Definitions.<Module>.h 相当)。
//   #include <ZnCore/Misc/Api.h>
//   #if defined(ZEN_CORE_DLL)            // そのモジュールがDLLのとき(自分+依存側に伝播)
//   #  if defined(ZEN_CORE_EXPORTS)      // そのモジュール自身をコンパイル中(dllexport側)
//   #    define ZNCORE_API ZEN_API_EXPORT
//   #  else                              // 依存側(dllimport側)
//   #    define ZNCORE_API ZEN_API_IMPORT
//   #  endif
//   #else                                // モノリシック(Lib): 空
//   #  define ZNCORE_API
//   #endif
// ある特定モジュールだけDLL化(混在)しても、他モジュールの <MODULE>_API は空のままで安全。
