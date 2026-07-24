// ResSkinnedMesh の実体(ZnMeshCook/SkinnedMesh.h が完全型になる TU。unique_ptr<不完全型> 対策の
// out-of-line 特殊メンバもここ)。
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include "ResMeshCommon.h" // ToDefaultMaterialIds
#include <utility>

namespace zen
{
	ResSkinnedMesh::ResSkinnedMesh() = default;
	ResSkinnedMesh::~ResSkinnedMesh() = default;
	ResSkinnedMesh::ResSkinnedMesh(ResSkinnedMesh&&) noexcept = default;
	ResSkinnedMesh& ResSkinnedMesh::operator=(ResSkinnedMesh&&) noexcept = default;

	const SkinnedRenderMeshView* ResSkinnedMesh::MeshData() const noexcept
	{
		return _mesh ? &_mesh->view : nullptr;
	}

	bool ResSkinnedMesh::Serialize(const ResourceLoadContext& ctx)
	{
		// cooked バイト列(ctx.payload=ResourceManager が読了済み)から view を開く(ResStaticMesh と同形)。
		auto mesh{ std::make_unique<LoadedSkinnedRenderMesh>() };
		if (!ReadSkinnedMeshAsset(ctx.header, ctx.payload, ctx.path, *mesh) || mesh->view.base.vertices.empty())
		{
			return false;
		}
		_skeletonGuid = mesh->view.skeletonGuid;
		_boundsMin = mesh->view.base.boundsMin;
		_boundsMax = mesh->view.base.boundsMax;
		_defaultMaterials = ToDefaultMaterialIds(mesh->view.base.defaultMaterials);
		_mesh = std::move(mesh);
		return true;
	}
}
