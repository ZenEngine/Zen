#include <ZnRenderer/RenderGraph/FrameGraphTexture2D.h>

namespace zen
{
	void FrameGraphTexture2D::create(const Desc& /*desc*/, void* /*allocator*/)
	{
		// トランジェントリソースの生成はここで行う。
		// Import されたリソース（スワップチェーンバックバッファ等）では呼ばれない。
	}

	void FrameGraphTexture2D::destroy(const Desc& /*desc*/, void* /*allocator*/)
	{
		// トランジェントリソースの破棄はここで行う。
		// Import されたリソースでは呼ばれない。
	}

	void FrameGraphTexture2D::preWrite(const Desc& /*desc*/, uint32_t /*flags*/, void* /*ctx*/)
	{
		// リソースバリアのトランジションはパスの execute ラムダ内で明示的に行う。
	}

	void FrameGraphTexture2D::preRead(const Desc& /*desc*/, uint32_t /*flags*/, void* /*ctx*/)
	{
		// リソースバリアのトランジションはパスの execute ラムダ内で明示的に行う。
	}
}
