#pragma once

// ウェッジごとの属性二次形式と最適配置の辺縮約簡約(MeshletBuildOptions::simplifier = Hoppe。Docs/Design/MeshletCookQuality.md §19)。
// - 二次形式: 位置は面の平面までの距離の 2 乗、属性は「面内の勾配で線形な属性場を、点を面へ 3D で射影した所で評価した値」との差の 2 乗
//   (Hoppe 1999 "New Quadric Metric for Simplifying Meshes with Appearance Attributes" §4)。属性は位置が同じ頂点のウェッジ(属性の違う複製)
//   ごとに持つ(同 §5)。面積で重み付けして足す。
// - 縮約の候補(端点、段階 ② では最適な位置も)をウェッジごとに解いた属性で評価して順位を付ける。最適な位置は、属性を消去した 3×3 の縮約形(Schur 補元)で
//   位置を先に解き、属性は位置を代入して閉じた式で求める(Hoppe & Marschner 2000 "Efficient Minimization of New Quadric Metric" §3)。
//   体積を保つ線形拘束(Hoppe 1999 §6.2 / Lindstrom & Turk 1998)を足す。特異な方向は中点に留める(固有値の小さい方向を捨てる擬似逆行列)。
//   近傍の外・裏返り・面の法線が大きく回る解は、中点・端点へ退避する。
// - 不連続線(UV の継ぎ目・硬いエッジ)と開いた縁は固定しない。辺を含み面に垂直な平面の二次形式(Garland & Heckbert 1997 の境界の拘束)を
//   その辺の両端に足して形を保つ(Hoppe 1999 §5)。Lock(グループ境界・サブメッシュ境界)の頂点は位置も属性も動かさない。
// - 法線はウェッジごとに解いて出力で正規化する。出力のウェッジで、自分の面の法線が解いた法線から hardEdgeDegrees より離れる面があれば、
//   面の向きでまとめ直して別の頂点(= 硬いエッジ)にする。
#include <ZnMeshCook/RenderMesh.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	// HoppeSimplifySettings(設定)は RenderMesh.h(MeshletBuildOptions::hoppe が持つ)。

	/** 持ち越し(HoppeQuadricUpdate::Carry)の 1 回の呼び出しが出した二次形式の差分(中身は HoppeSimplify.cpp)。 */
	struct HoppeCarryDelta;

	struct HoppeSimplifyResult final
	{
		std::vector<uint32_t> indices; // 出力の index 列(mesh.vertices の index。末尾へ足した頂点を含みうる)
		// 形の誤差 = 行った縮約の「位置の二次形式の値 ÷ 面積の和」の最大の平方根(面の平面までの距離の面積加重の二乗平均の根。上界ではなく近似)。
		float shapeError{ 0.0f };
		// 属性の誤差 = 同じく属性の項(重み付き = 長さの単位)の最大の平方根。
		float attributeError{ 0.0f };
		// 位置 + 属性の合計の最大の平方根(縮約ごとの合計の最大。shapeError と attributeError の二乗和以下)。
		float error{ 0.0f };
		// 消した部品・耳の三角形の半径の最大(部品の誤差。呼び出し側は辺の長さの上限を掛けた後の下限に入れる = PruneFreeComponents と同じ扱い)。
		float partRemovalError{ 0.0f };
		uint32_t appendedVertices{ 0 };
		uint32_t hardEdgeSplits{ 0 }; // 硬いエッジのために足した頂点
		uint32_t movedBoundaryPositions{ 0 }; // 動いた位置のうち、入力で開いた縁か不連続線の上にあったもの
		// 目標に届かなかったとき、残った辺が縮約できない理由ごとの数(両端が固定 / リンク条件 / 固定同士の辺を失う / 候補の位置が使えない)。
		uint32_t stalledEdges[4]{ 0, 0, 0, 0 };
		uint32_t nonManifoldLockedPositions{ 0 }; // 3 枚以上が使う辺の端点として固定した位置(Lock 以外)
		bool relaxedTopology{ false }; // 位相の規則で止まり、規則を外して続けた(HoppeSimplifySettings::relaxTopologyWhenStalled)
		// 属性の重みの尺度(§21 の診断): 入力から決めた値と、実際に使った値(基準 / store があればそちら)。
		double inputMeanEdge{ 0.0 };
		double inputUvDensity{ 0.0 };
		double usedMeanEdge{ 0.0 };
		double usedUvDensity{ 0.0 };
		// 持ち越しの差分(store を渡したときだけ。呼び出し側が結果を採ったら HoppeQuadricStore::Commit に渡す)。
		std::shared_ptr<const HoppeCarryDelta> carry{};
	};

	/**
	* 元の面の二次形式を段をまたいで持ち越す入れ物(HoppeQuadricUpdate::Carry。MeshletCookQuality.md §21 の診断)。
	* - Initialize: LOD0 全体の面から、頂点(ウェッジ)ごと・位置ごとの二次形式を作る(重みは settings.reference。valid でなければ入力から)。
	* - SimplifyHoppe に渡すと、入力の頂点の二次形式を面からではなくここから読む(無い頂点は今の面から作る)。
	* - 結果を採ったら Commit(段の中では読む値を変えない = 差分を溜める)、段の終わりに EndLevel で反映する。
	*   グループ境界の頂点は、各グループの差分(縮約で足した分)をそれぞれ足す。
	*/
	class HoppeQuadricStore final
	{
	public:
		struct Impl;
		HoppeQuadricStore();
		~HoppeQuadricStore();
		HoppeQuadricStore(const HoppeQuadricStore&) = delete;
		HoppeQuadricStore& operator=(const HoppeQuadricStore&) = delete;

		void Initialize(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
			const std::vector<uint32_t>& indices, const HoppeSimplifySettings& settings);
		void Commit(const HoppeSimplifyResult& result);
		void EndLevel();
		// 診断(テスト): indices が参照する頂点の、持ち越した二次形式の面積(α)の和 ÷ 3。縮約は二次形式を足すだけなので、部品を消さなければ
		// LOD0 の面積の和と一致する(段で作り直す方式なら今の面の面積になる)。
		[[nodiscard]] double AreaSum(const std::vector<uint32_t>& indices) const;
		[[nodiscard]] const Impl* GetImpl() const { return _impl.get(); }

	private:
		std::unique_ptr<Impl> _impl;
	};

	/** 属性の重みの尺度(平均辺長・UV 密度)を indices の面から決める(SimplifyHoppe が入力から決めるのと同じ値)。 */
	[[nodiscard]] HoppeWeightReference ComputeHoppeWeightReference(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<uint32_t>& indices);

	/**
	* indices(mesh.vertices の index。3/三角形)を targetIndexCount 以下まで辺縮約で減らす(進まなければそこで止まる)。
	* - 位置が動いた / 属性が変わった頂点は mesh.vertices(と vertexAttributes があればそれも)の末尾へ足し、positionRemap を同じ長さへ伸ばす。
	*   元の頂点は書き換えない。
	* - lock: 頂点ごとの meshopt_SimplifyVertex_Lock(位置と属性を固定する。短ければ足りない分は 0 扱い)。位置が同じ頂点のどれかが Lock なら
	*   その位置は動かない。
	* - 属性 = 法線・UV0・[色]・[UV1](vertexAttributeFlags)。接線は解かず、出力で新しい法線へ直交化する(w は元のまま)。
	* - store(null 可): HoppeQuadricUpdate::Carry の持ち越し。渡すと二次形式と重みを store から読み、result.carry に差分を返す。
	* 決定的(同じ入力で同じ出力)。
	*/
	[[nodiscard]] HoppeSimplifyResult SimplifyHoppe(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices, const HoppeSimplifySettings& settings,
		size_t targetIndexCount, const HoppeQuadricStore* store = nullptr);
}
