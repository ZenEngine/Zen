// ResAnimClip の実体(ZnMeshCook/SkinnedMesh.h が完全型になる TU。unique_ptr<不完全型> 対策の
// out-of-line 特殊メンバもここ)。
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <memory>
#include <utility>

namespace zen
{
	ResAnimClip::ResAnimClip() = default;
	ResAnimClip::~ResAnimClip() = default;
	ResAnimClip::ResAnimClip(ResAnimClip&&) noexcept = default;
	ResAnimClip& ResAnimClip::operator=(ResAnimClip&&) noexcept = default;

	bool ResAnimClip::Serialize(const ResourceLoadContext& ctx)
	{
		auto clip{ std::make_unique<AnimClipData>() };
		if (!ReadAnimClipAsset(ctx.header, ctx.payload, ctx.path, *clip) || clip->frameCount == 0)
		{
			return false;
		}
		_clip = std::move(clip);
		return true;
	}
}
