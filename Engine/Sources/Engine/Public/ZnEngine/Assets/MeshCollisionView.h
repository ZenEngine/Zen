#pragma once
#include <ZnMeshCook/RenderMesh.h> // CollisionHullRange / CollisionHullPoint / CollisionPolicy
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	/**
	* `ResStaticMesh::CollisionData()` の答え(Collision.md §3-3)。「利用方針が None」「形状データが無い」
	* 「未ロード(物理 bulk が evict 済み)」を区別する — 結線層はこれで pending/警告/スキップを分ける。
	*/
	enum class CollisionDataState : uint8_t
	{
		NotLoaded = 0, // 物理 bulk が常駐していない(EnsureCpuBulk で取得可)。cooked 復号失敗も含む
		PolicyNone,    // 解決後モードが None(データ有無に関わらず当てない)
		NoShapeData,   // 解決後モードは Simple/Complex だが該当データが空(cook 警告済み)
		Ready,         // view 有効
	};

	struct MeshCollisionQuery final
	{
		CollisionDataState state{ CollisionDataState::NotLoaded };
		CollisionShapeKind kind{ CollisionShapeKind::None }; // 解決後の種別(PolicyNone なら None)
		// Ready のとき有効(Simple = hulls/points[/indices]、Complex = complexPositions/complexIndices)。
		// span は Res の物理 bulk を指す = 保持中は PhysicsBulkLease で evict を止めること。
		Span<const CollisionHullRange> hulls{};
		Span<const CollisionHullPoint> points{};
		Span<const uint32_t> hullIndices{};
		Span<const CollisionHullPoint> complexPositions{};
		Span<const uint32_t> complexIndices{};

		[[nodiscard]] bool IsReady() const noexcept { return state == CollisionDataState::Ready; }
	};
}
