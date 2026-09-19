#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 海洋の四分木 cut(純関数。Docs/Design/Ocean.md §1「有限被覆」)。
	* ノードは**世界格子の絶対座標**でキー付けする(lod, gx, gz。gx = floor(worldX / size(lod)))ので、
	* カメラ移動で root が再配置されても既存ノードのキーは変わらない(VB プールが再利用される)。
	* root = 最粗 LOD の辺長でスナップしたカメラセルを中心に 3×3。距離 < 辺長 × lodDistanceScale で分割する。
	* **restricted quadtree**: 分割の前提条件として 4 隣接のカバーを先に(再帰的・予算込みで)割るので、
	* 予算がどこで尽きても隣接 LOD 差 ≤1 が不変条件として成立する(辺は常に吸着可能)。斜め隣接は制約しないので
	* 角は最大 2 段粗いノードと共有し得る = ComputeOceanCornerLodDelta で角ごとに持つ。
	*/
	struct OceanNodeKey final
	{
		uint32_t lod{ 0 };
		int32_t gridX{ 0 };
		int32_t gridZ{ 0 };

		[[nodiscard]] bool operator==(const OceanNodeKey&) const noexcept = default;
		/** 全順序(lod → gz → gx)。cut は昇順に並ぶ。 */
		[[nodiscard]] uint64_t Packed() const noexcept
		{
			const uint64_t gx{ static_cast<uint64_t>(static_cast<uint32_t>(gridX + (1 << 27)) & 0x0FFFFFFFu) };
			const uint64_t gz{ static_cast<uint64_t>(static_cast<uint32_t>(gridZ + (1 << 27)) & 0x0FFFFFFFu) };
			return (static_cast<uint64_t>(lod) << 56) | (gz << 28) | gx;
		}
	};

	struct OceanCutParams final
	{
		float lod0SizeMeters{ 256.0f }; // LOD0 ノード辺長(= patchLength。1 頂点 = 1 texel)
		uint32_t lodCount{ 5 };         // LOD0..4(root = lodCount-1)
		float lodDistanceScale{ 1.0f };
		uint32_t maxNodes{ 64 };
		float oceanY{ 0.0f };           // 海面高度
		float heightBound{ 1.0f };      // 距離判定用の y 半幅(振幅上限)
	};

	/** cut を計算する(出力は Packed 昇順)。 */
	ZNRENDERER_API void ComputeOceanCut(const OceanCutParams& params, const Vector3f& cameraPos, std::vector<OceanNodeKey>& outCut);

	/** 隣が 1 段粗い辺のビット(bit0 = -X / bit4 = +X / bit8 = -Z / bit12 = +Z)。cut は Packed 昇順前提。 */
	ZNRENDERER_API uint32_t ComputeOceanEdgeLodDelta(const OceanCutParams& params, const std::vector<OceanNodeKey>& cut, const OceanNodeKey& node);

	/**
	* 角を共有するノード(自分以外の 3 セル)のうち最も粗いものとの LOD 差(0..2)を角ごとの nibble で返す:
	* (-X,-Z) @0 / (+X,-Z) @4 / (-X,+Z) @8 / (+X,+Z) @12。自分より細かいノードは差 0。cut は Packed 昇順前提。
	* 頂点生成は共有頂点を「最も粗い共有ノード」の規則で作る(OceanVertexGen.slang「共有境界の一致」)。
	*/
	ZNRENDERER_API uint32_t ComputeOceanCornerLodDelta(const OceanCutParams& params, const std::vector<OceanNodeKey>& cut, const OceanNodeKey& node);

	[[nodiscard]] inline float OceanNodeSize(const OceanCutParams& params, const uint32_t lod) noexcept
	{
		return params.lod0SizeMeters * static_cast<float>(1u << lod);
	}
}
