// ResSkeleton の実体(ZnMeshCook/SkinnedMesh.h が完全型になる TU。unique_ptr<不完全型> 対策の
// out-of-line 特殊メンバもここ)。
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <utility>

namespace zen
{
	ResSkeleton::ResSkeleton() = default;
	ResSkeleton::~ResSkeleton() = default;
	ResSkeleton::ResSkeleton(ResSkeleton&&) noexcept = default;
	ResSkeleton& ResSkeleton::operator=(ResSkeleton&&) noexcept = default;

	ResSkeleton ResSkeleton::FromSkeletonData(SkeletonData skeleton)
	{
		ResSkeleton result{};
		result._skeleton = std::make_unique<SkeletonData>(std::move(skeleton));
		return result;
	}

	bool ResSkeleton::LoadProduct(ResourceLoadContext& ctx)
	{
		// ResourceManager が読んだ payload/header をそのまま渡す(ファイル再オープン無し)。
		// SkeletonData は joints/名前を所有する変換結果なので blob は保持しない(借用で足りる)。
		auto skeleton{ std::make_unique<SkeletonData>() };
		if (!ReadSkeletonAsset(ctx.header, ctx.payload.Bytes(), *skeleton) || skeleton->joints.empty())
		{
			return false;
		}
		_skeleton = std::move(skeleton);
		return true;
	}
}
