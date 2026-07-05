#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <utility>

namespace zen
{
	// RenderMeshData が完全型になる本 TU で特殊メンバを out-of-line 定義する(unique_ptr<不完全型> 対策)。
	ResStaticMesh::ResStaticMesh() = default;
	ResStaticMesh::~ResStaticMesh() = default;
	ResStaticMesh::ResStaticMesh(ResStaticMesh&&) noexcept = default;
	ResStaticMesh& ResStaticMesh::operator=(ResStaticMesh&&) noexcept = default;

	ResStaticMesh ResStaticMesh::FromData(rhi::Device& device, GpuUploadManager& uploads, const RenderMeshData& data, const Guid& sourceGuid)
	{
		ResStaticMesh asset{};
		asset.SetSourceGuid(sourceGuid);
		asset._boundsMin = data.boundsMin;
		asset._boundsMax = data.boundsMax;
		asset._renderResource = StaticMeshRenderResource::Create(device, uploads, data, u8"StaticMesh");
		return asset;
	}

	bool ResStaticMesh::Serialize(const ResourceLoadContext& ctx)
	{
		// cooked mesh(payload+bulk)の復号は ZnMeshCook が真実。path 経由で RenderMeshData へ読む(guid は
		// ResourceManager がヘッダから設定済み)。ctx.payload は使わない=mesh は独自形式で bulk を要すため。
		auto mesh{ std::make_unique<RenderMeshData>() };
		if (!ReadMeshAssetFile(ctx.path, *mesh) || mesh->vertices.empty())
		{
			return false;
		}
		_boundsMin = mesh->boundsMin;
		_boundsMax = mesh->boundsMax;
		_pendingMesh = std::move(mesh);
		return true;
	}

	void ResStaticMesh::PostLoad(const ResourceInitContext& ctx)
	{
		if (!_pendingMesh)
		{
			return;
		}
		_renderResource = StaticMeshRenderResource::Create(ctx.device, ctx.uploads, *_pendingMesh, u8"StaticMesh");
		_pendingMesh.reset(); // GPU 化後の CPU コピーは解放。
	}

	void ResStaticMesh::Destroy(rhi::Device& device)
	{
		_renderResource.Destroy(device);
	}
}
