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
		// 形の誤差 = 行った縮約の「位置の二次形式の値 ÷ 面積の和」の最大の平方根。開いた縁・不連続線の拘束と部品削除も下限にする。
		// 面の距離の面積加重の二乗平均に基づく近似で、距離の上界ではない。拘束の項は boundaryWeight / seamWeight の平方根にも比例する。
		float shapeError{ 0.0f };
		// 属性の誤差 = 同じく属性の項(重み付き = 長さの単位)の最大の平方根。
		float attributeError{ 0.0f };
		// 位置 + 属性の合計の最大の平方根(形の誤差と同じ下限を含む。shapeError 以上、shapeError と attributeError の二乗和の平方根以下)。
		// 属性の項は settings.reportedAttributeScale 倍して足す(§39。既定 1)。
		float error{ 0.0f };
		// 消した部品・耳の三角形の半径の最大(部品の誤差。呼び出し側は辺の長さの上限を掛けた後の下限に入れる = PruneFreeComponents と同じ扱い)。
		float partRemovalError{ 0.0f };
		uint32_t appendedVertices{ 0 };
		// 足した頂点ごとの (足した頂点, そのウェッジの元の入力頂点)。呼び出し側が三角形の材質を引くのに使う(足した頂点は入力の三角形に現れないため。§117.4)。
		std::vector<std::pair<uint32_t, uint32_t>> appendedOrigins;
		// 出力の三角形ごとの「入力の三角形の番号」(入力の index 列の i / 3。indices と同じ並び)。縮約は三角形を消すか残すかなので、残った三角形は
		// 入力の 1 枚に対応する。呼び出し側は材質などの三角形ごとの値をここから引く(頂点の多数決では、材質の境をまたいで潰れた三角形を取り違える)。
		std::vector<uint32_t> sourceTriangles;
		// settings.recordCostCurve のとき: 行った縮約ごとの(縮約後の三角形数, 費用)。行った順。
		std::vector<std::pair<uint32_t, double>> costCurve;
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
		// 時間の内訳(MeshletCookQuality.md §112.5 の計測。秒。PlatformInstant で測る = 計測の費用は呼び出しあたり数十 ns)。
		double profileEvaluateSeconds{ 0.0 };  // EvaluateCollapse(候補の評価。積むときと取り出すとき)
		double profileRecomputeSeconds{ 0.0 }; // RecomputeAround(memoryless の作り直し。中の評価の時間も含む)
		double profileCollapseSeconds{ 0.0 };  // Collapse(位相の更新・頂点の追加)
		double profileTotalSeconds{ 0.0 };     // RunQueue 全体
		uint64_t profileEvaluations{ 0 };      // EvaluateCollapse の回数
		uint64_t profilePops{ 0 };             // ヒープから取り出した回数
		uint64_t profileStalePops{ 0 };        // そのうち版の不一致・死んだ位置で捨てた回数
		uint64_t profileHeapMaxSize{ 0 };      // ヒープの最大の大きさ
		// EvaluateCollapse の内訳(秒): [0] 位相の検査(固定・リンク条件・縁)、[1] ウェッジの組と二次形式の和、[2] 最適な位置(K の組み立て・体積・固有分解)、[3] 候補ごとの属性の解と費用
		double profileEvaluatePhaseSeconds[4]{ 0.0, 0.0, 0.0, 0.0 };
		// §115.2: traceBox が有効なときだけ埋まる。
		std::vector<HoppeCollapseTrace> traces{};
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

	/** 順位フックへ渡す途中の形(計測用)。三角形ごとに 3 つの頂点(位置 xyz・法線 xyz)。頂点はウェッジごと(index は positions / normals の要素番号 ÷ 3)。 */
	struct HoppePreviewMesh final
	{
		std::vector<float> positions{};
		std::vector<float> normals{};
		std::vector<uint32_t> indices{};
	};

	/**
	* 縮約候補の順位を外から決める計測用のフック(MeshletCookQuality.md §50。既定では使わない = cook の経路は変えない)。
	* - candidates(N)> 1 かつ残りの index 数が startIndexCount 以下のとき、キューから費用の低い順に有効な候補を N 本取り出し、各候補を**状態の写し**に
	*   適用した形(HoppePreviewMesh)を evaluate に渡して点数を取り、最小の候補を本体へ適用する。同点・evaluate が null のときは費用順の先頭 = 既定と同じ順。
	*   取り出した残りの候補は取り出したときの費用のままキューへ戻す(= 既定と同じキューの状態)。候補の辺・配置・属性の解き直し・境界の固定は変えない。
	* - 試しは写しの上で行うので本体の二次形式・属性・隣接・キューは変わらない(HoppeRankingHookWithoutEvaluatorMatchesDefault が検査)。
	* - 点数は呼び手が決める(元メッシュとの画像差など)。outEvaluations に evaluate の呼び出し回数を足す(費用の計測)。
	*/
	struct HoppeRankingHook final
	{
		uint32_t candidates{ 0 };
		size_t startIndexCount{ 0 };
		double (*evaluate)(void* context, const HoppePreviewMesh& preview){ nullptr };
		void* context{ nullptr };
		uint64_t* outEvaluations{ nullptr };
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
	* - hook(null 可): 候補の順位を外から決める計測用(HoppeRankingHook)。null か candidates <= 1 なら従来どおり。
	* 決定的(同じ入力で同じ出力)。
	*/
	[[nodiscard]] HoppeSimplifyResult SimplifyHoppe(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices, const HoppeSimplifySettings& settings,
		size_t targetIndexCount, const HoppeQuadricStore* store = nullptr, const HoppeRankingHook* hook = nullptr);
}
