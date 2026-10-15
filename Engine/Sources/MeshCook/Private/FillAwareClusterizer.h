#pragma once

// 充填を考える空間分割のクラスタ化(Docs/Design/MeshletCookQuality.md §14.3)。
// 軸平行の再帰二分割(三角形の重心の並びで切る)で、分割候補の費用 = SAH + 充填の罰(分割で増えるクラスタ数の下限)+ 接続性の罰
// (左右の両方に現れる頂点 = 切った頂点の割合)。分割候補の費用に「満杯にならないクラスタの数」を入れる考え方は nv_cluster_builder
// (NVIDIA、Apache-2.0)の underfill の費用に倣った(考え方だけ。コードは参照していない)。
// 制約: クラスタ = 三角形 ≤ maxTriangles かつ 一意頂点 ≤ maxVertices(頂点は index で数える = 継ぎ目の複製は別の頂点)。
// 材質の境界は呼び出し側(1 回の呼び出し = 1 サブメッシュの三角形 / 1 グループの簡約結果)で守る。
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	struct FillAwareClusterSettings final
	{
		uint32_t maxVertices{ 128 };
		uint32_t maxTriangles{ 128 };
		/** 分割で増えるクラスタ数の下限 1 つあたりの費用(SAH は親で正規化して 0〜1 程度)。 */
		float fillWeight{ 1.0f };
		/** 切った頂点の割合(左右の両方に現れる頂点 ÷ 小さい側の頂点数)の重み。0 = 接続性を見ない。 */
		float connectivityWeight{ 0.0f };
		/**
		* 見積もりのクラスタ数がこれ以下になった節は、それ以上は二分割せず、節の三角形を接続性で詰める貪欲なクラスタ化(meshopt_buildMeshlets)で
		* 葉にする(空間分割の局所性は節の範囲で保ち、二分割の「三角形数がクラスタの倍数で切れない」端数を避ける)。0 / 1 = 使わない(純粋な二分割)。
		*/
		uint32_t greedyLeafClusters{ 0 };
	};

	/** 1 クラスタ = 頂点の範囲と三角形の範囲(meshopt_Meshlet と同じ形)。 */
	struct FillAwareCluster final
	{
		uint32_t vertexOffset{ 0 };
		uint32_t triangleOffset{ 0 }; // localTriangles の byte 位置(3 / 三角形)
		uint32_t vertexCount{ 0 };
		uint32_t triangleCount{ 0 };
	};

	struct FillAwareClusters final
	{
		std::vector<FillAwareCluster> clusters{};
		std::vector<uint32_t> vertices{};     // グローバル頂点 index
		std::vector<uint8_t> triangles{};     // クラスタ内の頂点番号(3 / 三角形)
	};

	/**
	* indices(3 / 三角形。グローバル頂点 index)をクラスタに分ける。positions = 頂点の位置(float3 が先頭、stride バイト間隔)。
	* 出力は入力の三角形を全部 1 回ずつ含み(巡回順は保つ)、クラスタは深さ優先の順(空間的に近いものが並ぶ)。決定的。
	*/
	[[nodiscard]] FillAwareClusters BuildFillAwareClusters(const std::vector<uint32_t>& indices, const float* positions, size_t positionStride,
		const FillAwareClusterSettings& settings);
}
