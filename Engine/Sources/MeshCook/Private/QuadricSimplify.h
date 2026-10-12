#pragma once

// 属性込みの二次誤差(QEM)+ 最適配置の辺縮約簡約(Docs/Design/MeshletCookQuality.md §8)。
// 縮約した頂点を「二次誤差が最小になる新しい位置」へ置く(既存の頂点へ潰すだけの簡約は、同じ三角形数で石の縁や細い棒の
// 誤差が 2〜3 倍大きい = 同書 §7 の比較)。位置は平面の二次形式の最小解、属性は辺上の補間(段ごとに流れない)。縮約の優先度と
// 段の誤差は Hoppe の拡張二次形式(位置 + 重み付き属性)で測る(稜線・継ぎ目をまたぐ縮約は後回しになる)。
// 出典: Garland & Heckbert 1997 "Surface Simplification Using Quadric Error Metrics"、
//       Garland & Heckbert 1998 "Simplifying Surfaces with Color and Texture using Quadric Error Metrics"、
//       Hoppe 1999 "New Quadric Metric for Simplifying Meshes with Appearance Attributes"(ウェッジごとの属性)。
#include <ZnMeshCook/RenderMesh.h>

#include <cstdint>
#include <vector>

namespace zen
{
	struct QuadricSimplifyResult final
	{
		std::vector<uint32_t> indices; // 出力の index 列(3/三角形。mesh.vertices の index。末尾へ足した頂点を含みうる)
		float error{ 0.0f };           // 行った縮約の二次誤差の最大の平方根(位置 + 重み付き属性。メッシュの単位)
		float displacement{ 0.0f };    // 頂点が入力の位置から動いた距離の最大(診断用。段の誤差には使わない)
		uint32_t appendedVertices{ 0 };
	};

	/**
	* indices(mesh.vertices の index。3/三角形)を targetIndexCount 以下まで辺縮約で減らす。
	* - 位置が動いた / 属性が変わった頂点は mesh.vertices(と vertexAttributes があればそれも)の末尾へ足し、positionRemap を同じ長さへ伸ばす。
	* - weights: 属性の重み(法線 3・UV0 2・[色 4]・[UV1 2] の順 = BuildExtendedSimplifyAttributes と同じ)。重み 0 の属性は誤差に入れず
	*   辺に沿った補間で運ぶ。
	* - lock: 頂点ごとの meshopt_SimplifyVertex_Lock(位置と属性を固定する。固定した頂点同士の辺は潰さない。短ければ足りない分は 0 扱い)。
	*   継ぎ目は固定しない(またいだ分の属性差は拡張二次形式の費用に入る。MeshletBoundaryPricing.md D1 / D4 d)。
	* 位置が同じ頂点(positionRemap)は 1 つの位置として縮約し、属性が違う複製(ウェッジ)はそれぞれ自分の属性を解く。
	*/
	[[nodiscard]] QuadricSimplifyResult SimplifyQuadric(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices, const std::vector<float>& weights,
		size_t targetIndexCount);
}
