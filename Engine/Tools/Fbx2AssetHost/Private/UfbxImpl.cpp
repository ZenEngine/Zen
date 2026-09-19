// ufbx の実装展開はこの TU の 1 回だけ(ufbx.c は C だが C++ としてもビルド可能=公式サポート)。
// .c を直接 include し、ヘッダだけを include する他 TU と衝突しないようにする(TinyGltfImpl.cpp と同じ作法)。
#include <ZnCore/Misc/ThirdPartyWarnings.h>

#if defined(_MSC_VER)
	// C4756(定数演算のオーバーフロー)はコード生成段の警告で warning(push, 0) では抑止されない。
	// ufbx は無限大を定数式(1e300*1e300 等)で意図的に作るため、この TU に限って明示的に無効化する。
	#pragma warning(disable: 4756)
#endif

ZEN_THIRD_PARTY_INCLUDES_START
#include <ufbx.c>
ZEN_THIRD_PARTY_INCLUDES_END
