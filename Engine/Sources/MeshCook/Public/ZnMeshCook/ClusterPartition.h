#pragma once

// クラスタ(メッシュレット)を「頂点を共有する・近い」もの同士でグループに分ける(Docs/Design/MeshletCookQuality.md §11)。
// meshopt_partitionClusters と同じ入力に、頂点ごとの重みと「共有が少ない隣接を切る」しきい値を足したもの。重みは、前の段でグループ境界
// だった(固定されて簡約できなかった)頂点を共有する隣接を優先して、古い境界をグループの内側に入れるために使う。
#include <ZnMeshCook/GraphPartition.h> // GraphPartitionBackend(§100)
#include <cstddef>
#include <cstdint>

namespace zen
{
	struct ClusterPartitionInput final
	{
		const uint32_t* clusterIndices{ nullptr };     // クラスタごとの頂点 index を連結したもの(位置の代表に remap 済み)
		size_t totalIndexCount{ 0 };
		const uint32_t* clusterIndexCounts{ nullptr }; // クラスタごとの index 数(合計 = totalIndexCount)
		size_t clusterCount{ 0 };
		const float* vertexPositions{ nullptr };       // null 可。各頂点の先頭 12 B が float3
		size_t vertexCount{ 0 };
		size_t vertexPositionsStride{ 0 };
		/**
		* 頂点ごとの重み(null = 全部 1)。2 つのクラスタをつなぐ強さ = 共有する頂点の重みの和。
		* 契約: 1 つのグループ(上限 targetPartitionSize + targetPartitionSize / 3 クラスタ)が共有する頂点の重みの和が uint32 に収まること
		* (呼び出し側が重みの上限で守る。あふれると強い隣接のスコアが 0 になって選ばれない)。
		*/
		const uint32_t* vertexWeights{ nullptr };
		/** 共有する頂点の数(重み無し)がこれ未満の隣接は切る(角で触れるだけの隣を相手にしない)。0 = 切らない。 */
		uint32_t minSharedVertices{ 0 };
		size_t targetPartitionSize{ 8 };               // 1 グループの目標クラスタ数(上限 = 目標 + 目標 / 3)
		/** 隣接で併合しきれなかった小さいグループを、つながりなしに空間の近さで併合する(位置があるときだけ。既定 true)。false は §96 の比較用。 */
		bool spatialMerge{ true };
		/** PartitionClustersGraphCut の二分割の実装(GraphPartition.h。§100)。 */
		GraphPartitionBackend graphBackend{ GraphPartitionBackend::Own };
		/** PartitionClustersGraphCut を METIS の k-way(PartitionGraphKway)で行う(§100 の印 GKM)。graphBackend が Metis のときだけ意味を持つ。 */
		bool graphKway{ false };
	};

	/**
	* クラスタをグループに分け、destination[i] にクラスタ i のグループ番号を書く(clusterCount 要素)。返り値 = グループ数。
	* vertexWeights が null で minSharedVertices が 0 なら meshopt_partitionClusters と同じ結果。
	*/
	[[nodiscard]] size_t PartitionClustersWeighted(uint32_t* destination, const ClusterPartitionInput& input);

	/**
	* 同じ入力を、境界を最小にするグラフ分割で分ける(Docs/Design/MeshletCookQuality.md §53)。クラスタのグラフ = 隣接の重み(共有する頂点の重みの和。
	* minSharedVertices 未満の隣接は切る)・重心(位置があれば)。再帰的な二分割で、グループの大きさ ≤ targetPartitionSize + targetPartitionSize / 3。
	* 返り値 = グループ数。決定的。
	*/
	[[nodiscard]] size_t PartitionClustersGraphCut(uint32_t* destination, const ClusterPartitionInput& input);

	/** 上と同じで、グループの数を指定する(0 = ⌈クラスタ数 / targetPartitionSize⌉)。上限に収まらない塊はさらに分けるので、指定より多くなりうる。 */
	[[nodiscard]] size_t PartitionClustersGraphCut(uint32_t* destination, const ClusterPartitionInput& input, size_t groupCount);
}
