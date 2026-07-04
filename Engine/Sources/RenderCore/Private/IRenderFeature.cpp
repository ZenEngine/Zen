#include <ZnRenderCore/IRenderFeature.h>

namespace zen
{
	// ヘッダオンリーの純粋インターフェイスだが、DLL エクスポート(ZNRENDERCORE_API)には
	// モジュール内での実体化点が必要なため、デストラクタだけ out-of-line にする。
	IRenderFeature::~IRenderFeature() = default;
}
