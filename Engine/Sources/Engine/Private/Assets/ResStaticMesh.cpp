#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include <utility>

namespace zen
{
	// RenderMeshData が完全型になる本 TU で特殊メンバを out-of-line 定義する(unique_ptr<不完全型> 対策)。
	ResStaticMesh::ResStaticMesh() = default;
	ResStaticMesh::~ResStaticMesh() = default;
	ResStaticMesh::ResStaticMesh(ResStaticMesh&&) noexcept = default;
	ResStaticMesh& ResStaticMesh::operator=(ResStaticMesh&&) noexcept = default;

	bool ResStaticMesh::Serialize(const ResourceLoadContext& ctx)
	{
		// cooked mesh(payload+bulk)の復号は ZnMeshCook が真実。path 経由で RenderMeshData へ読む(guid は
		// ResourceManager がヘッダから設定済み)。ctx.payload は使わない=mesh は独自形式で bulk を要すため。
		// runtime が読むのは ZPRB(MeshProduct)のみ — 既定マテリアルも product が運ぶ(§5)。
		auto mesh{ std::make_unique<RenderMeshData>() };
		if (!ReadMeshAssetFile(ctx.path, *mesh) || mesh->vertices.empty())
		{
			return false;
		}
		_boundsMin = mesh->boundsMin;
		_boundsMax = mesh->boundsMax;

		// slot 順の既定マテリアル(cook が焼いた永続 Materials 順。index = submesh.materialSlot)。
		_defaultMaterials.clear();
		_defaultMaterials.reserve(mesh->defaultMaterials.size());
		for (const Guid& guid : mesh->defaultMaterials)
		{
			_defaultMaterials.push_back(AssetId{ guid }); // 未割当 slot は無効 id のまま並びを保つ
		}

		_mesh = std::move(mesh); // CPU データは保持する(GPU 化と hot-reload の源泉はブリッジ層が引く)
		return true;
	}
}
