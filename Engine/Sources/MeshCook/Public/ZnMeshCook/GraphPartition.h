#pragma once

// 境界の辺を最小にするグラフ分割(Docs/Design/MeshletCookQuality.md §53)。
// 多段階の二分割: 重い辺の対を縮めて粗いグラフを作り(Karypis & Kumar 1998)、粗いグラフを領域の成長で分け、細かい段へ戻しながら
// 境界の節を移して切った辺の重みを減らす(Fiduccia & Mattheyses 1982)。乱数を使わない(決定的)。
// 使い道: メッシュレットの初期クラスタ化(三角形 → クラスタ。BuildGraphCutClusters)と、DAG のグループ化(クラスタ → グループ。
// ClusterPartition.h の PartitionClustersGraphCut)。
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 重み付きの無向グラフ(CSR)。辺は両向きに 1 本ずつ持つ(u の並びに v があれば v の並びに u が同じ重みである)。自己ループは持たない。
	* centroids は空か 3 × 節の数: 連結でないグラフで、育てている領域が止まったときに次に近い節を選ぶのに使う(空なら番号の小さい節)。
	*/
	struct PartitionGraph final
	{
		std::vector<uint32_t> offsets{};     // 節の数 + 1。節 u の隣接 = [offsets[u], offsets[u + 1])
		std::vector<uint32_t> neighbors{};
		std::vector<uint32_t> edgeWeights{}; // neighbors と同じ並び
		std::vector<uint32_t> nodeWeights{}; // 節の数
		std::vector<float> centroids{};      // 空か 3 × 節の数

		[[nodiscard]] uint32_t NodeCount() const { return offsets.empty() ? 0u : static_cast<uint32_t>(offsets.size() - 1); }
	};

	/**
	* 二分割の実装(MeshletCookQuality.md §100)。Own = 自前の多段階法(上の説明)。Metis = METIS 5.2 の METIS_PartGraphRecursive(2 分割・目標の重み比と
	* 許容を [minLeftWeight, maxLeftWeight] から渡す。seed 0 = 決定的)。ZEN_WITH_METIS が無いビルドでは Metis は使えない(IsMetisAvailable が false)。
	*/
	enum class GraphPartitionBackend : uint8_t
	{
		Own,
		Metis,
	};
	[[nodiscard]] bool IsMetisAvailable() noexcept;

	/**
	* 二分割。返り値 = 節ごとの側(0 = 左 / 1 = 右)。左の重みの和が [minLeftWeight, maxLeftWeight] に入る分け方のうち、切った辺の重みの和が
	* 小さいものを探す(最小の保証はない)。節の重みが粗くて範囲に入れられないときは、範囲に最も近い分け方を返す。節が 2 つ以上なら両側とも空でない。
	*/
	[[nodiscard]] std::vector<uint8_t> BisectGraph(const PartitionGraph& graph, uint64_t minLeftWeight, uint64_t maxLeftWeight,
		GraphPartitionBackend backend = GraphPartitionBackend::Own);

	/** 側の違う節を結ぶ辺の重みの和(各辺 1 回)。 */
	[[nodiscard]] uint64_t CutWeight(const PartitionGraph& graph, const std::vector<uint8_t>& side);

	/**
	* 節の重みが全部 1 のグラフを、再帰的な二分割で partCount 個(各塊の節の数 ≤ maxPartSize)の塊に分ける。各段の比率は ⌊k/2⌋ : ⌈k/2⌉ で、
	* 子は親の数を引き継ぐ(上限に収まらない塊はさらに分ける = 塊の数は partCount 以上になりうる)。返り値 = 節ごとの塊の番号(深さ優先の順で 0 から)。
	* outPartCount = 塊の数。
	*/
	[[nodiscard]] std::vector<uint32_t> PartitionGraphRecursive(const PartitionGraph& graph, uint32_t partCount, uint32_t maxPartSize,
		uint32_t& outPartCount, GraphPartitionBackend backend = GraphPartitionBackend::Own);

	/**
	* 節の重みが全部 1 のグラフを METIS の k-way 分割(METIS_PartGraphKway・切った辺の重みの最小化・seed 0)で partCount 個に分け、節の数が
	* maxPartSize を超えた塊だけ再帰的な二分割(Metis)で分け直す(塊の数は partCount 以上になりうる)。返り値 = 節ごとの塊の番号。outPartCount = 塊の数。
	* ZEN_WITH_METIS が無いビルドでは PartitionGraphRecursive(Own)に落とす。
	*/
	[[nodiscard]] std::vector<uint32_t> PartitionGraphKway(const PartitionGraph& graph, uint32_t partCount, uint32_t maxPartSize, uint32_t& outPartCount);

	struct GraphCutClusterSettings final
	{
		uint32_t maxVertices{ 128 };
		uint32_t maxTriangles{ 128 };
		/** 二分割の実装(§100)。 */
		GraphPartitionBackend backend{ GraphPartitionBackend::Own };
		/**
		* 見積もるクラスタ数 = 三角形 / (maxTriangles × これ) と 頂点 / (maxVertices × これ) の大きい方(切り上げ)。1 = 満杯を狙う。
		* 格子 64 × 64 では 1.0 が貪欲と同じクラスタ数で共有する辺が理論上の最小(8 × 8 の正方形)、0.9 / 0.95 はクラスタが増えて辺も減らない(§53)。
		*/
		float fillTarget{ 1.0f };
	};

	/** 1 クラスタ = 頂点の範囲と三角形の範囲(meshopt_Meshlet と同じ形)。 */
	struct GraphCutCluster final
	{
		uint32_t vertexOffset{ 0 };
		uint32_t triangleOffset{ 0 }; // triangles の byte 位置(3 / 三角形)
		uint32_t vertexCount{ 0 };
		uint32_t triangleCount{ 0 };
	};

	struct GraphCutClusters final
	{
		std::vector<GraphCutCluster> clusters{};
		std::vector<uint32_t> vertices{}; // グローバル頂点 index
		std::vector<uint8_t> triangles{}; // クラスタ内の頂点番号(3 / 三角形)
		uint64_t cutEdges{ 0 };           // 診断: 別のクラスタの三角形と共有する辺(位置で数える)の数
	};

	/**
	* indices(3 / 三角形。グローバル頂点 index)を、三角形の双対グラフ(辺を位置で共有する三角形を結ぶ)の再帰的な二分割でクラスタに分ける。
	* クラスタ = 三角形 ≤ maxTriangles かつ 一意頂点(index で数える)≤ maxVertices。positions = 頂点の位置(float3 が先頭、stride バイト間隔、
	* vertexCount 個)。出力は入力の三角形を全部 1 回ずつ含み(巡回順は保つ)、クラスタは深さ優先の順。決定的。
	*/
	[[nodiscard]] GraphCutClusters BuildGraphCutClusters(const std::vector<uint32_t>& indices, const float* positions, size_t positionStride,
		size_t vertexCount, const GraphCutClusterSettings& settings);
}
