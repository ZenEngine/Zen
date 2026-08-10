#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include "ResMeshCommon.h" // ToDefaultMaterialIds
#include <utility>

namespace zen
{
	// LoadedRenderMesh が完全型になる本 TU で特殊メンバを out-of-line 定義する(unique_ptr<不完全型> 対策)。
	ResStaticMesh::ResStaticMesh() = default;
	ResStaticMesh::~ResStaticMesh() = default;
	ResStaticMesh::ResStaticMesh(ResStaticMesh&&) noexcept = default;
	ResStaticMesh& ResStaticMesh::operator=(ResStaticMesh&&) noexcept = default;

	const RenderMeshView* ResStaticMesh::MeshData() const noexcept
	{
		return _mesh ? &_mesh->view : nullptr;
	}

	bool ResStaticMesh::LoadProduct(ResourceLoadContext& ctx)
	{
		// cooked mesh(payload+bulk)の復号は ZnMeshCook が真実。payload は**所有権ごと**渡す
		// (コピー無し・ファイル再オープン無し)。bulk チャンクだけ path から読む。
		// guid は ResourceManager がヘッダから設定済み。
		auto mesh{ std::make_unique<LoadedRenderMesh>() };
		if (!ReadMeshAsset(ctx.header, std::move(ctx.payload), ctx.path, *mesh) || mesh->view.vertices.empty())
		{
			return false;
		}
		_boundsMin = mesh->view.boundsMin;
		_boundsMax = mesh->view.boundsMax;
		// 統計キャッシュ: レンダー CPU bulk は GPU 化直後に evict され view の span が空になるため、
		// カウントはここで確定しておく(プレビューのメッシュ統計オーバーレイ等が読む)。
		_vertexCount = static_cast<uint32_t>(mesh->view.vertices.size());
		_indexCount = static_cast<uint32_t>(mesh->view.indices.size());

		// slot 順の既定マテリアル(cook が焼いた永続 Materials 順。index = submesh.materialSlot)。
		_defaultMaterials = ToDefaultMaterialIds(mesh->view.defaultMaterials);

		_mesh = std::move(mesh); // cooked バイト列は保持する(GPU 化と hot-reload の源泉はブリッジ層が引く)
		_bulkEvicted = false;
		return true;
	}

	void ResStaticMesh::EvictBulk()
	{
		// レンダー CPU(頂点/index/meshlet 群)だけ解放する。payload の識別・subMeshes・凸包・フラグと
		// complex コリジョンは常駐のまま=物理/可視化/bounds は evict 後も従来どおり動く。
		if (_mesh)
		{
			_mesh->EvictRenderBulk();
		}
		_bulkEvicted = true;
	}

	void ResStaticMesh::AdoptBulk(Resource& fresh)
	{
		// EnsureCpuBulk が decode した同 id の新インスタンスから cooked バイト一式を引き取る
		// (メタ=bounds/マテリアル対応は同一 cook 由来なので不変)。
		if (fresh.TypeId() == kTypeId)
		{
			ResStaticMesh& other{ static_cast<ResStaticMesh&>(fresh) };
			if (other._mesh)
			{
				_mesh = std::move(other._mesh);
				_bulkEvicted = false;
			}
		}
	}
}
