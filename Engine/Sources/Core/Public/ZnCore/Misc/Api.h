#pragma once

/**
* モジュール公開シンボルのエクスポート/インポート注釈の基盤。
*
* 設計:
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

// 「モジュールは暗黙リンク(静的登録)で束ねる」の既定フラグ。Debug のモジュール DLL も import lib で
// 暗黙リンクされる(ロード時に静的 registrar が走る)ので 1 のまま。0 は「ModuleManager::LoadModule が
// DLL を明示ロードして InitializeModule() を呼ぶ」運用でだけ使う(プラグインは ZEN_DYNAMIC_MODULE で個別に選ぶ)。
// 注: <MODULE>_API の export/import 判定は per-module の ZEN_<MODULE>_DLL、メモリオーバーライドの展開は
//     ZEN_MODULE_DLL_EXPORTS(ビルドシステムが DLL 出力のプロジェクトにだけ定義)で行い、このフラグとは独立。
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

// 各モジュールは自分のAPIヘッダで以下の形(per-module)を手書きする。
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
