#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnAsset/AssetFile.h> // AssetChunkSource(ページ本体の CAS blob)
#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnMeshCook/RenderMesh.h>
#include "ResMeshCommon.h" // ToDefaultMaterialIds
#include <utility>

namespace zen
{
	// LoadedRenderMesh が完全型になる本 TU で特殊メンバを out-of-line 定義する(unique_ptr<不完全型> 対策)。
	ResStaticMesh::ResStaticMesh() = default;
	ResStaticMesh::~ResStaticMesh() = default;
	// atomic(リース数)は move できないため手書き(登録済み Resource は移動されない=登録前の値運搬専用)。
	ResStaticMesh::ResStaticMesh(ResStaticMesh&& other) noexcept
		: Resource{ std::move(other) }
		, _boundsMin{ other._boundsMin }
		, _boundsMax{ other._boundsMax }
		, _vertexCount{ other._vertexCount }
		, _indexCount{ other._indexCount }
		, _bulkEvicted{ other._bulkEvicted }
		, _physicsEvictPending{ other._physicsEvictPending }
		, _collisionHash{ other._collisionHash }
		, _physicsLeases{ other._physicsLeases.load(std::memory_order_relaxed) }
		, _defaultMaterials{ std::move(other._defaultMaterials) }
		, _mesh{ std::move(other._mesh) }
		, _pageChunkSource{ std::move(other._pageChunkSource) }
	{
	}
	ResStaticMesh& ResStaticMesh::operator=(ResStaticMesh&& other) noexcept
	{
		if (this != &other)
		{
			Resource::operator=(std::move(other));
			_boundsMin = other._boundsMin;
			_boundsMax = other._boundsMax;
			_vertexCount = other._vertexCount;
			_indexCount = other._indexCount;
			_bulkEvicted = other._bulkEvicted;
			_physicsEvictPending = other._physicsEvictPending;
			_collisionHash = other._collisionHash;
			_physicsLeases.store(other._physicsLeases.load(std::memory_order_relaxed), std::memory_order_relaxed);
			_defaultMaterials = std::move(other._defaultMaterials);
			_mesh = std::move(other._mesh);
			_pageChunkSource = std::move(other._pageChunkSource);
		}
		return *this;
	}

	//--- PhysicsBulkLease -------------------------------------------------------------------
	PhysicsBulkLease::~PhysicsBulkLease()
	{
		Reset();
	}

	PhysicsBulkLease& PhysicsBulkLease::operator=(PhysicsBulkLease&& other) noexcept
	{
		if (this != &other)
		{
			Reset();
			_mesh = other._mesh;
			other._mesh = nullptr;
		}
		return *this;
	}

	void PhysicsBulkLease::Reset()
	{
		if (_mesh != nullptr)
		{
			_mesh->ReleasePhysicsBulkLease();
			_mesh = nullptr;
		}
	}

	//--- ResStaticMesh ---------------------------------------------------------------------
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
		if (!ReadMeshAsset(ctx.header, std::move(ctx.payload), ctx.path, *mesh))
		{
			return false;
		}
		// 描画データ無し(Server profile の strip)は正常な product(物理と bounds だけ持つ)。
		// 描画ありなのに頂点が空なのは破損。ただしページ化メッシュは LOD0 の頂点を持たず、根ブロックが描画データ
		// (MeshStreaming.md §4.7。整合は ReadMeshAsset が検証済み)。
		const MeshStreamingView& streaming{ mesh->view.streaming };
		if (mesh->view.hasRenderData && mesh->view.vertices.empty() && mesh->view.packedVertexStream.empty()
			&& !(streaming.paged && !streaming.rootBlock.empty()))
		{
			return false;
		}
		_boundsMin = mesh->view.boundsMin;
		_boundsMax = mesh->view.boundsMax;
		// ページ化メッシュ: ページ本体の CAS blob をこの世代で開いてピンする(無い・大きさ違いはロード失敗 = fail-loud)。
		_pageChunkSource.reset();
		if (streaming.paged)
		{
			_pageChunkSource = AssetChunkSource::OpenCas(ctx.path, mesh->pageChunk);
			if (_pageChunkSource == nullptr)
			{
				return false;
			}
		}
		// 統計キャッシュ: レンダー CPU bulk は GPU 化直後に evict され view の span が空になるため、
		// カウントはここで確定しておく(プレビューのメッシュ統計オーバーレイ等が読む)。
		// ページ化メッシュは元メッシュの数を product が持つ(LOD0 の span は無い)。
		_vertexCount = streaming.paged ? streaming.lod0VertexCount
			: !mesh->view.packedVertexStream.empty() ? mesh->view.packedVertexCount : static_cast<uint32_t>(mesh->view.vertices.size());
		_indexCount = streaming.paged ? streaming.lod0TriangleCount * 3u : static_cast<uint32_t>(mesh->view.indices.size());
		_collisionHash = mesh->view.collisionHash;

		// slot 順の既定マテリアル(cook が焼いた永続 Materials 順。index = submesh.materialSlot)。
		_defaultMaterials = ToDefaultMaterialIds(mesh->view.defaultMaterials);

		_mesh = std::move(mesh); // cooked バイト列は保持する(GPU 化と hot-reload の源泉はブリッジ層が引く)
		_bulkEvicted = !_mesh->renderResident;
		_physicsEvictPending = false;
		return true;
	}

	void ResStaticMesh::EvictBulk()
	{
		// 描画グループ(頂点/index/meshlet 群/植生)だけ解放する。payload の識別・subMeshes・ハル表・フラグと
		// 物理グループは常駐のまま=物理/可視化/bounds は evict 後も従来どおり動く。
		if (_mesh)
		{
			_mesh->EvictRenderBulk();
		}
		_bulkEvicted = true;
	}

	void ResStaticMesh::AdoptBulk(Resource& fresh)
	{
		// EnsureCpuBulk が decode した同 id の新インスタンスから、**欠けているグループだけ**引き取る
		// (メタ=bounds/マテリアル対応は同一 cook 由来なので不変)。描画だけ・物理だけの再取得を両立する。
		if (fresh.TypeId() != kTypeId)
		{
			return;
		}
		ResStaticMesh& other{ static_cast<ResStaticMesh&>(fresh) };
		if (!other._mesh)
		{
			return;
		}
		if (!_mesh)
		{
			_mesh = std::move(other._mesh);
			_pageChunkSource = std::move(other._pageChunkSource); // 同じ cook 由来(ページ本体の blob も同じ)
			_bulkEvicted = !_mesh->renderResident;
			_physicsEvictPending = false;
			return;
		}
		if (!_mesh->renderResident)
		{
			_mesh->AdoptRenderBulkFrom(*other._mesh);
			_bulkEvicted = !_mesh->renderResident;
		}
		if (!_mesh->physicsResident)
		{
			_mesh->AdoptPhysicsBulkFrom(*other._mesh);
			_physicsEvictPending = false;
		}
	}

	bool ResStaticMesh::EvictPhysicsBulk()
	{
		if (!_mesh || !_mesh->physicsResident)
		{
			_physicsEvictPending = false;
			return true;
		}
		if (_physicsLeases.load(std::memory_order_acquire) != 0)
		{
			_physicsEvictPending = true; // ワーカーが読んでいる間は延期(Collision.md §3-3-b)
			return false;
		}
		_mesh->EvictPhysicsBulk();
		_physicsEvictPending = false;
		return true;
	}

	bool ResStaticMesh::HasPhysicsBulkResident() const noexcept
	{
		return _mesh && _mesh->physicsResident;
	}

	bool ResStaticMesh::FlushDeferredPhysicsEvict()
	{
		if (!_physicsEvictPending)
		{
			return false;
		}
		return EvictPhysicsBulk();
	}

	PhysicsBulkLease ResStaticMesh::AcquirePhysicsBulkLease() const noexcept
	{
		_physicsLeases.fetch_add(1, std::memory_order_acq_rel);
		return PhysicsBulkLease{ this };
	}

	void ResStaticMesh::ReleasePhysicsBulkLease() const noexcept
	{
		_physicsLeases.fetch_sub(1, std::memory_order_acq_rel);
		// 延期された evict はゲームスレッドの FlushDeferredPhysicsEvict / 次回 EvictPhysicsBulk が実行する
		// (ワーカーからバッファを触らない)。
	}

	CollisionDefaultPolicy ResStaticMesh::CollisionDefault() const noexcept
	{
		if (!_mesh)
		{
			return CollisionDefaultPolicy::Auto;
		}
		switch (_mesh->view.collisionDefault)
		{
		case static_cast<uint32_t>(CollisionDefaultPolicy::None):    return CollisionDefaultPolicy::None;
		case static_cast<uint32_t>(CollisionDefaultPolicy::Simple):  return CollisionDefaultPolicy::Simple;
		case static_cast<uint32_t>(CollisionDefaultPolicy::Complex): return CollisionDefaultPolicy::Complex;
		default: return CollisionDefaultPolicy::Auto; // 未知の値は Auto(旧 product/前方互換)
		}
	}

	MeshCollisionQuery ResStaticMesh::CollisionData(MeshCollisionRequest request) const noexcept
	{
		MeshCollisionQuery query{};
		if (!_mesh)
		{
			query.state = CollisionDataState::NotLoaded;
			return query;
		}
		const RenderMeshView& view{ _mesh->view };
		// データの有無は cook 時の情報(ハル表=payload、点列/complex の有無=view のフラグ)で判定する
		// = 物理 bulk が evict 済みでも PolicyNone/NoShapeData は答えられ、NotLoaded は
		// 「本当に読みたいデータが常駐していない」ときだけになる。
		const bool hasHulls{ !view.collisionHulls.empty() && view.hasHullPoints };
		const bool hasComplex{ view.hasComplexCollision };
		const bool complexFallback{ (view.collisionFlags & kCollisionFlagUseComplexAsSimple) != 0 };
		query.kind = ResolveCollisionShapeKind(CollisionDefault(), request, hasHulls, hasComplex, complexFallback);
		if (query.kind == CollisionShapeKind::None)
		{
			query.state = CollisionDataState::PolicyNone;
			return query;
		}
		if (!HasCollisionShapeData(query.kind, hasHulls, hasComplex))
		{
			query.state = CollisionDataState::NoShapeData;
			return query;
		}
		if (!_mesh->physicsResident)
		{
			query.state = CollisionDataState::NotLoaded;
			return query;
		}
		query.state = CollisionDataState::Ready;
		if (query.kind == CollisionShapeKind::Simple)
		{
			query.hulls = view.collisionHulls;
			query.points = view.collisionHullPoints;
			query.hullIndices = view.collisionHullIndices;
		}
		else
		{
			query.complexPositions = view.complexPositions;
			query.complexIndices = view.complexIndices;
		}
		return query;
	}
}
