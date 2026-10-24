#pragma once

// 集合体(葉群)簡約(Foliage.md M5)。葉のような「互いに頂点を共有しない小さな要素」の集合は
// 辺縮約で粗くできない(要素は段階的に細らず、最後に丸ごと潰れる = M0 の計測)。
// 代わりに「近接する要素を統合して 1 枚の四角形へ置換」し、**総面積を保存**しながら要素数を半減する。
// 出典の考え方: 遠景で残すべきは個々の葉ではなく樹冠の被覆(投影面積)という HZD/ Nanite Foliage 共通の
// 前提。実装は独自(Morton 順の隣接ペアリング + 主軸法線 + 面積等価の正方形)。
#include <ZnMeshCook/RenderMesh.h>

#include <cstdint>
#include <vector>

namespace zen
{
	/** 1 要素(連結成分)= グローバル頂点 index の三つ組列(3/三角形)。 */
	using AggregateElement = std::vector<uint32_t>;

	/**
	* index 列を位置一致(positionRemap)で連結成分に分ける。要素順は決定的(最初に現れた三角形の順)。
	*/
	[[nodiscard]] std::vector<AggregateElement> SplitConnectedComponents(
		const std::vector<uint32_t>& indices, const std::vector<unsigned int>& positionRemap);

	/**
	* 葉要素(三角形数 <= leafMaxTriangles の成分)を近接ペアで統合し、面積等価の四角形(2 三角形)へ置換する。
	* 新頂点は mesh.vertices の末尾へ追加され(positionRemap も同じ長さへ伸ばす)、返り値はその index 列。
	* ペアが作れない要素(奇数の余り)は元の三角形のまま返す。
	* outMaxError = 置換で生じた最大の位置誤差(元要素の頂点 → 新四角形の中心距離。DAG の lodError 用に保守的)。
	* elements が 1 個以下なら統合せず元のまま返し、outProgressed=false。
	*/
	struct AggregateMergeResult final
	{
		std::vector<uint32_t> indices;
		float maxError{ 0.0f };
		bool progressed{ false };
	};
	[[nodiscard]] AggregateMergeResult MergeLeafElements(
		RenderMeshData& mesh, std::vector<unsigned int>& positionRemap,
		const std::vector<AggregateElement>& elements);

	/**
	* 植生頂点ストリーム(Foliage.md M3)を全メッシュレット三角形の連結成分から作る。
	* 三角形数 <= leafMaxTriangles の成分 = 葉(kind 1、pivot = 面積重心)、それ以外 = 幹/枝(kind 0、pivot = 自身)。
	* 統合四角形(DAG の粗段)も 1 成分 = 葉として扱われる。phase は成分 index のハッシュ。
	* 結果は mesh.foliageVertices(vertices と同 index)。
	*/
	void BuildFoliageVertexStream(RenderMeshData& mesh, const std::vector<unsigned int>& positionRemap,
		size_t leafMaxTriangles);
}
