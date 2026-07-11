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
		auto mesh{ std::make_unique<RenderMeshData>() };
		if (!ReadMeshAssetFile(ctx.path, *mesh) || mesh->vertices.empty())
		{
			return false;
		}
		_boundsMin = mesh->boundsMin;
		_boundsMax = mesh->boundsMax;
		_mesh = std::move(mesh); // CPU データは保持する(GPU 化と hot-reload の源泉はブリッジ層が引く)
		return true;
	}
}
