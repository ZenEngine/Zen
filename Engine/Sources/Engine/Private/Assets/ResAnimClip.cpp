// ResAnimClip の実体(ZnMeshCook/SkinnedMesh.h が完全型になる TU。unique_ptr<不完全型> 対策の
// out-of-line 特殊メンバもここ)。
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <utility>

namespace zen
{
	ResAnimClip::ResAnimClip() = default;
	ResAnimClip::~ResAnimClip() = default;
	ResAnimClip::ResAnimClip(ResAnimClip&&) noexcept = default;
	ResAnimClip& ResAnimClip::operator=(ResAnimClip&&) noexcept = default;

	ResAnimClip ResAnimClip::FromClipData(AnimClipData clip)
	{
		ResAnimClip result{};
		result._clip = std::make_unique<AnimClipData>(std::move(clip));
		return result;
	}

	bool ResAnimClip::LoadProduct(ResourceLoadContext& ctx)
	{
		// AnimClipData は全要素を所有する変換結果なので blob は保持しない(借用で足りる)。
		auto clip{ std::make_unique<AnimClipData>() };
		if (!ReadAnimClipAsset(ctx.header, ctx.payload.Bytes(), ctx.path, *clip) || clip->frameCount == 0)
		{
			return false;
		}
		_clip = std::move(clip);
		return true;
	}
}
