// ResSkeleton の実体(ZnMeshCook/SkinnedMesh.h が完全型になる TU。unique_ptr<不完全型> 対策の
// out-of-line 特殊メンバもここ)。
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <memory>
#include <utility>

namespace zen
{
	ResSkeleton::ResSkeleton() = default;
	ResSkeleton::~ResSkeleton() = default;
	ResSkeleton::ResSkeleton(ResSkeleton&&) noexcept = default;
	ResSkeleton& ResSkeleton::operator=(ResSkeleton&&) noexcept = default;

	bool ResSkeleton::Serialize(const ResourceLoadContext& ctx)
	{
		// ResourceManager が読んだ ctx.payload/header をそのまま渡す(ファイル再オープン無し)。
		auto skeleton{ std::make_unique<SkeletonData>() };
		if (!ReadSkeletonAsset(ctx.header, ctx.payload, *skeleton) || skeleton->joints.empty())
		{
			return false;
		}
		_skeleton = std::move(skeleton);
		return true;
	}
}
