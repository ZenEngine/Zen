#pragma once

/**
* サードパーティ(外部)ヘッダを include する区間だけ、当方の厳しい警告設定(/WX・W4 等)を緩める。
* 外部コードの警告で自分のビルドを落とさないための仕組み。UEの THIRD_PARTY_INCLUDES_START / _END 相当。
* 一次コードの警告検出は維持したまま、外部ヘッダ起因の警告のみをこの区間で抑制する。
*
* 使い方:
*   ZEN_THIRD_PARTY_INCLUDES_START
*   #include <external/foo.hpp>
*   #include <external/bar.hpp>
*   ZEN_THIRD_PARTY_INCLUDES_END
*
* 実装メモ: #pragma はマクロ本体に直接書けないため、MSVCは __pragma、clang/GCCは _Pragma を使う。
* 抑制リストの追加が必要になったら、各 call site ではなくこのヘッダ1箇所だけを直す。
*/

#if defined(_MSC_VER)

	// 警告レベルを0へ push(= C4100 等を含め外部ヘッダの警告を一括無効化)→ END で pop して復帰。
	#define ZEN_THIRD_PARTY_INCLUDES_START __pragma(warning(push, 0))
	#define ZEN_THIRD_PARTY_INCLUDES_END   __pragma(warning(pop))

#elif defined(__clang__)

	#define ZEN_THIRD_PARTY_INCLUDES_START \
		_Pragma("clang diagnostic push") \
		_Pragma("clang diagnostic ignored \"-Wunused-parameter\"") \
		_Pragma("clang diagnostic ignored \"-Wunused-variable\"") \
		_Pragma("clang diagnostic ignored \"-Wunused-function\"") \
		_Pragma("clang diagnostic ignored \"-Wdeprecated-declarations\"") \
		_Pragma("clang diagnostic ignored \"-Wsign-conversion\"") \
		_Pragma("clang diagnostic ignored \"-Wshadow\"") \
		_Pragma("clang diagnostic ignored \"-Wold-style-cast\"")
	#define ZEN_THIRD_PARTY_INCLUDES_END _Pragma("clang diagnostic pop")

#elif defined(__GNUC__)

	#define ZEN_THIRD_PARTY_INCLUDES_START \
		_Pragma("GCC diagnostic push") \
		_Pragma("GCC diagnostic ignored \"-Wunused-parameter\"") \
		_Pragma("GCC diagnostic ignored \"-Wunused-variable\"") \
		_Pragma("GCC diagnostic ignored \"-Wunused-function\"") \
		_Pragma("GCC diagnostic ignored \"-Wdeprecated-declarations\"")
	#define ZEN_THIRD_PARTY_INCLUDES_END _Pragma("GCC diagnostic pop")

#else

	#define ZEN_THIRD_PARTY_INCLUDES_START
	#define ZEN_THIRD_PARTY_INCLUDES_END

#endif
