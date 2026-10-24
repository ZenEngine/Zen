#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 地形の quadtree cut(純関数。GPU 資源に触れない=単体テスト対象)。TerrainFeature はこの上に
	* MeshFeature への差分反映と頂点生成の dispatch を載せるだけ。
	*
	* - ノード表は cook 順(粗→細・ルート先頭)。子 (2x+dx, 2z+dz) は (lod-1) 格子の NodeAt で引く。
	* - 分割条件: ノード AABB とカメラの距離 < 辺長 × lodDistanceScale。**ヒステリシス**: 直前の cut で
	*   既に分割されていたノードは 距離 < 辺長 × scale × mergeHysteresis まで分割を維持する(境界で
	*   往復するカメラが毎フレーム分割/併合を繰り返してノード VB の再生成が暴れるのを防ぐ)。
	*   ジオモーフ(TerrainMorph.h)は 距離 = 2 × 子辺長 × scale で子が親と一致するので、[1, hyst) の間は
	*   子が親と同一形状のまま残るだけ=見た目は変わらない。
	* - 予算 maxNodes は「分割しない」だけで、ノードは捨てない(ルートは常に全部描く)。
	* - 隣接 LOD 差 ≤1 は粗い側の追加分割で収束させる(予算切れの辺は差 2 のまま=微小亀裂を許容)。
	*/
	struct TerrainCutNode final
	{
		uint32_t lod{ 0 };
		int32_t gridX{ 0 };
		int32_t gridZ{ 0 };
		float minHeight{ 0.0f };
		float maxHeight{ 0.0f };
		bool resident{ true }; // 高さテクスチャあり(無いノードは分割先に選ばれない)
	};

	struct TerrainCutParams final
	{
		Vector3f origin{ 0.0f, 0.0f, 0.0f }; // 地形原点(地形ローカル座標系での AABB 計算に使う)
		float sectorSizeMeters{ 128.0f };     // LOD0 ノード辺長
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };
		uint32_t lodCount{ 5 };
		uint32_t rootCount{ 0 };
		float lodDistanceScale{ 1.0f };
		float mergeHysteresis{ 1.1f };        // ≥1。1 = ヒステリシス無し
		uint32_t maxNodes{ 96 };
		Span<const TerrainCutNode> nodes{};
	};

	inline constexpr uint32_t kTerrainCutInvalidNode{ 0xFFFFFFFFu };

	/** (lod, gx, gz) → node index の表(ノード表は不変なので 1 回作って使い回す)。 */
	struct TerrainCutGrid final
	{
		std::vector<uint32_t> indexByLod[16]{};
		uint32_t lodCount{ 0 };
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };

		[[nodiscard]] uint32_t GridWidth(const uint32_t lod) const noexcept { return (sectorsX + (1u << lod) - 1) >> lod; }
		[[nodiscard]] uint32_t GridHeight(const uint32_t lod) const noexcept { return (sectorsZ + (1u << lod) - 1) >> lod; }
		// Debug(Renderer = DLL)でテストから直接呼ぶためメンバ関数単位でエクスポート(構造体全体だと std::vector で C4251)。
		[[nodiscard]] ZNRENDERER_API uint32_t NodeAt(uint32_t lod, int32_t gx, int32_t gz) const noexcept;
		[[nodiscard]] ZNRENDERER_API uint32_t ChildIndex(const TerrainCutParams& params, uint32_t nodeIndex, uint32_t dx, uint32_t dz) const noexcept;
	};

	ZNRENDERER_API void BuildTerrainCutGrid(const TerrainCutParams& params, TerrainCutGrid& outGrid);

	/** ノード辺長(m)。 */
	[[nodiscard]] inline float TerrainCutNodeSize(const TerrainCutParams& params, const uint32_t lod) noexcept
	{
		return params.sectorSizeMeters * static_cast<float>(1u << lod);
	}

	/** ノード AABB(地形ローカル)と点の距離。 */
	[[nodiscard]] ZNRENDERER_API float TerrainCutNodeDistance(const TerrainCutParams& params, const TerrainCutNode& node, const Vector3f& p);
	/** ノード AABB(地形ローカル)と点の最遠距離(ジオモーフの状態判定用)。 */
	[[nodiscard]] ZNRENDERER_API float TerrainCutNodeFarDistance(const TerrainCutParams& params, const TerrainCutNode& node, const Vector3f& p);

	/**
	* cut を計算する(出力は node index 昇順)。previousCut は直前フレームの cut(昇順。空 = ヒステリシス無し)。
	*/
	ZNRENDERER_API void ComputeTerrainCut(const TerrainCutParams& params, const TerrainCutGrid& grid, const Vector3f& cameraLocal,
		const std::vector<uint32_t>& previousCut, std::vector<uint32_t>& outCut);

	/** 隣が 1 段粗い cut ノードに覆われている辺(bit0 = -X / bit4 = +X / bit8 = -Z / bit12 = +Z)。cut は昇順前提。 */
	[[nodiscard]] ZNRENDERER_API uint32_t ComputeTerrainEdgeLodDelta(const TerrainCutParams& params, const TerrainCutGrid& grid,
		const std::vector<uint32_t>& cut, uint32_t nodeIndex);
}
