// ResSkeleton / ResSkinnedMesh / ResAnimClip の実体(ZnMeshCook/SkinnedMesh.h が完全型になる TU)。
// 3 型とも ResStaticMesh と同形の薄い CPU 保持なので 1 TU にまとめる。
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <utility>

namespace zen
{
	//------------------------------------------------------------------
	// ResSkeleton
	//------------------------------------------------------------------
	ResSkeleton::ResSkeleton() = default;
	ResSkeleton::~ResSkeleton() = default;
	ResSkeleton::ResSkeleton(ResSkeleton&&) noexcept = default;
	ResSkeleton& ResSkeleton::operator=(ResSkeleton&&) noexcept = default;

	bool ResSkeleton::Serialize(const ResourceLoadContext& ctx)
	{
		auto skeleton{ std::make_unique<SkeletonData>() };
		if (!ReadSkeletonAssetFile(ctx.path, *skeleton) || skeleton->joints.empty())
		{
			return false;
		}
		_skeleton = std::move(skeleton);
		return true;
	}

	//------------------------------------------------------------------
	// ResSkinnedMesh
	//------------------------------------------------------------------
	ResSkinnedMesh::ResSkinnedMesh() = default;
	ResSkinnedMesh::~ResSkinnedMesh() = default;
	ResSkinnedMesh::ResSkinnedMesh(ResSkinnedMesh&&) noexcept = default;
	ResSkinnedMesh& ResSkinnedMesh::operator=(ResSkinnedMesh&&) noexcept = default;

	bool ResSkinnedMesh::Serialize(const ResourceLoadContext& ctx)
	{
		auto mesh{ std::make_unique<SkinnedRenderMeshData>() };
		if (!ReadSkinnedMeshAssetFile(ctx.path, *mesh) || mesh->base.vertices.empty())
		{
			return false;
		}
		_skeletonGuid = mesh->skeletonGuid;
		_boundsMin = mesh->base.boundsMin;
		_boundsMax = mesh->base.boundsMax;
		_defaultMaterials.clear();
		_defaultMaterials.reserve(mesh->base.defaultMaterials.size());
		for (const Guid& guid : mesh->base.defaultMaterials)
		{
			_defaultMaterials.push_back(AssetId{ guid }); // 未割当 slot は無効 id のまま並びを保つ
		}
		_mesh = std::move(mesh);
		return true;
	}

	//------------------------------------------------------------------
	// ResAnimClip
	//------------------------------------------------------------------
	ResAnimClip::ResAnimClip() = default;
	ResAnimClip::~ResAnimClip() = default;
	ResAnimClip::ResAnimClip(ResAnimClip&&) noexcept = default;
	ResAnimClip& ResAnimClip::operator=(ResAnimClip&&) noexcept = default;

	bool ResAnimClip::Serialize(const ResourceLoadContext& ctx)
	{
		auto clip{ std::make_unique<AnimClipData>() };
		if (!ReadAnimClipAssetFile(ctx.path, *clip) || clip->frameCount == 0)
		{
			return false;
		}
		_clip = std::move(clip);
		return true;
	}
}
