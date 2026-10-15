#pragma once

// 簡約の後に、三角形の角(ウェッジ)ごとに法線・接線を元の面から取り直す(MeshletBuildOptions::attributeResolve。
// Docs/Design/MeshletCookQuality.md §18)。考え方は Hoppe 1999 / Hoppe & Marschner 2000 の「属性をウェッジごとに持ち、縮約後に解き直す」。
// 元の面 = そのグループが覆う LOD0 の三角形(呼び出し側が段ごとに LOD0 をクラスタへ分けて持つ = PartitionSourceTriangles)。
#include <ZnMeshCook/RenderMesh.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	struct WedgeResolveSettings final
	{
		/** true = 角の 1/3 の範囲の標本の面積重み付き平均(Fit)、false = 角から重心側へ寄せた 1 点(Point)。 */
		bool fit{ false };
		/** 同じ頂点の角を 1 頂点にまとめる法線の角度の余弦(これ以上なら溶接)。 */
		float weldCos{ 0.0f };
	};

	struct WedgeResolveStats final
	{
		uint32_t corners{ 0 };          // 見た角(Lock されていない頂点の角)
		uint32_t unmatchedCorners{ 0 }; // 同じ向きの元の面が見つからず元の値のままにした角
		uint32_t appendedVertices{ 0 }; // mesh.vertices の末尾へ足した頂点
		uint32_t splitVertices{ 0 };    // 角を 2 つ以上の頂点に分けた頂点
	};

	/**
	* indices(三角形の列。入出力)の角の法線・接線を sourceTriangles(元の面の三角形の列。頂点は mesh.vertices の index)から取り直す。
	* - lock[v] の meshopt_SimplifyVertex_Lock(= 1)が立つ頂点の角は変えない(index もそのまま)。lock が短ければ足りない分は Lock なし。
	* - 候補の元の面は、出力の三角形の面法線との内積が 0.5 を超える(60° 以内の)ものだけ。見つからない角は元の頂点の値のまま。
	* - 同じ頂点の角を法線で貪欲にまとめ(三角形の順。決定的)、まとめた法線が元の頂点の法線とほぼ同じ(1° 未満)なら元の index を使い、
	*   そうでなければ元の頂点の複製(位置・UV・接線の w・追加属性は元のまま)を末尾へ足す。positionRemap も同じ位置の代表で伸ばす。
	*   判定は法線だけ(元の頂点を使う角は、取り直した接線が違っても元の接線のまま = 頂点を増やさない設計上の選択)。
	* 接線は取り直した値を法線に直交化する(退化したら元の接線、それも退化したら法線と最も揃わない軸から作る)。w(MikkTSpace の符号)は元のまま。
	* appendedFrom(null 可)には足した頂点ごとに複製元の頂点 index を足した順に積む。
	*/
	[[nodiscard]] WedgeResolveStats ResolveWedgeNormals(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices,
		const WedgeResolveSettings& settings, std::vector<uint32_t>* appendedFrom = nullptr);

	/**
	* sourceTriangles(元の面)を targets(出力の三角形の列の並び)へ分ける。各元の三角形は重心から最も近い出力の三角形(同じ向きを優先、
	* 無ければ向きを問わない)の属する列へ入る。返り値は targets と同じ長さで、元の三角形の順を保つ(決定的)。
	*/
	[[nodiscard]] std::vector<std::vector<uint32_t>> PartitionSourceTriangles(const RenderMeshData& mesh,
		const std::vector<uint32_t>& sourceTriangles, const std::vector<const std::vector<uint32_t>*>& targets);

	/**
	* 溶接の角度(度)を元のメッシュの硬いエッジから決める。indices が参照する頂点を位置の代表でまとめ、同じ位置で法線が 1° 以上違う
	* 頂点の組の最小の角度を位置ごとに集め、その下位 10% 点 × 0.9 を [25°, 60°] に収める。割れた位置が 16 未満なら 45°。
	*/
	[[nodiscard]] float EstimateWeldDegrees(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const std::vector<uint32_t>& positionRemap);
}
