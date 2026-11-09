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
		/**
		* true = 元の面を見ず、角の法線 = その角の出力の三角形の面法線(溶接の重み = 面積 / 3)、接線 = 元の接線(MeshletAttributeResolve::Geometric。§98)。
		* fit は無視する。sourceTriangles は使わない(空でよい)。
		*/
		bool geometric{ false };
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

	/** 位置の当てはめ(MeshletBuildOptions::positionFit。MeshletCookQuality.md §102)の設定。 */
	struct PositionFitSettings final
	{
		float maxMove{ 0.0f };     // 位置の代表ごとの移動の上限(world。0 以下 = 何もしない)
		uint32_t iterations{ 4 };  // Jacobi の反復
	};

	struct PositionFitStats final
	{
		uint32_t positions{ 0 };        // 動かせる位置(Lock・開いた縁を除く)
		uint32_t movedPositions{ 0 };   // 実際に動かした位置
		uint32_t appendedVertices{ 0 }; // 足した頂点
		float maxMove{ 0.0f };
		double moveSum{ 0.0 };
		double errorBefore{ 0.0 };      // 標本点から元の面への距離の二乗平均(当てはめの前)
		double errorAfter{ 0.0 };       // 同・後
	};

	/**
	* indices(出力の三角形の列。入出力)の、Lock(meshopt_SimplifyVertex_Lock)でも開いた縁(openBorder の位置の代表)でもない頂点の位置を、
	* 出力の三角形の標本点(9 点)から sourceTriangles(元の面)の最近点への二乗距離の和が小さくなるように動かす(Jacobi 反復・移動は位置の代表ごとに
	* maxMove 以内・三角形が裏返る移動はその回を戻す)。同じ位置の頂点(継ぎ目の複製)は一緒に動く。動かした位置の頂点は複製を末尾へ足して indices を
	* 付け替える(元の頂点は変えない)。positionRemap / appendedFrom は ResolveWedgeNormals と同じ契約。決定的。
	*/
	[[nodiscard]] PositionFitStats FitVertexPositions(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
		const std::vector<unsigned char>& openBorder, const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices,
		const PositionFitSettings& settings, std::vector<uint32_t>* appendedFrom = nullptr);

	/**
	* 溶接の角度(度)を元のメッシュの硬いエッジから決める。indices が参照する頂点を位置の代表でまとめ、同じ位置で法線が 1° 以上違う
	* 頂点の組の最小の角度を位置ごとに集め、その下位 10% 点 × 0.9 を [25°, 60°] に収める。割れた位置が 16 未満なら 45°。
	*/
	[[nodiscard]] float EstimateWeldDegrees(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const std::vector<uint32_t>& positionRemap);

	/** 法線の共有の選び直しと再最適化(MeshletAttributeResolve::Refit)の計測値。 */
	struct RefitStats final
	{
		uint64_t observations{ 0 };      // ラスタで両方が覆った画素(捨てた分を含む)
		uint64_t droppedWrongSide{ 0 };  // 目標の法線が出力の面法線と逆向きで捨てた観測
		uint64_t observationBytes{ 0 };  // 観測の配列の大きさ
		uint32_t corners{ 0 };           // 解いた角(Lock 以外)
		uint32_t budget{ 0 };            // 組の予算
		uint32_t groups{ 0 };            // 併合後の組の数(Lock の頂点を含む)
		uint32_t merges{ 0 };
		uint32_t revertedGroups{ 0 };   // 解き直しが当てはめの損失を増やしたので元の法線に戻した組
		uint32_t appendedVertices{ 0 };  // mesh.vertices の末尾へ足した頂点
		uint32_t inputVertices{ 0 };     // 入力が参照する一意な頂点(Lock を含む)。groups − inputVertices = 共有の分割で増えた組
		uint32_t reusedOriginal{ 0 };    // 元の頂点の index をそのまま使った組
		uint32_t matchedExisting{ 0 };   // 既にある別の頂点(前の段の複製など。位置・UV・色・接線の w が同じで法線が 1° 未満)と一致した組
		uint32_t reusedExisting{ 0 };    // そのうち settings.reuseExisting で実際にその頂点を使った組(false なら 0 = 複製を足す)
		double secondsObservations{ 0.0 }, secondsFit{ 0.0 }, secondsMerge{ 0.0 }, secondsRefit{ 0.0 };
	};
	/**
	* §51 A 案: indices(出力の三角形の列。入出力)の位置と接続を固定したまま、角の法線の共有を選び直して解き直す。目標 = sourceTriangles(元の面)の補間法線を
	* 固定方向集合の正射影ラスタで観測したもの。lock(meshopt_SimplifyVertex_Lock = 1)の頂点の角は変えない。組ごとの出力の頂点は、元の頂点の法線と 1° 未満で
	* 未使用なら元の index、それ以外は複製を末尾へ足す(positionRemap も伸ばす。接線は新しい法線へ直交化。appendedFrom に複製元を積む)。決定的。
	*/
	/**
	* §51: 元の面(資産の LOD0 全体)の固定方向の正射影ラスタ(深度 + 法線)。資産ごとに 1 回作り、RefitWedgeNormals に渡すとグループごとに元の面を
	* 描き直さない(DAG の cook 時間の主因)。観測の対応は「出力の画素の深度が元の面の深度と許容差の中」で取る(= 資産全体の遮蔽込み。元の面の
	* 他の部品に隠れる面は観測しない)。法線は ×127 の int8。
	*/
	struct RefitSourceRaster final
	{
		uint32_t size{ 0 };            // 1 方向の格子の一辺(0 = 空)
		float center[3]{ 0.0f, 0.0f, 0.0f };
		float radius{ 0.0f };          // 格子は [center − radius, center + radius] を覆う(全方向で同じ)
		float pixelWorld{ 0.0f };      // 1 画素の world 長
		std::vector<float> directions{}; // ×3(フィボナッチ球)
		std::vector<float> depth{};      // 方向ごとに size × size(方向に沿った距離。FLT_MAX = 無し)
		std::vector<int8_t> normal{};    // ×3
	};
	void BuildRefitSourceRaster(const RenderMeshData& mesh, const std::vector<uint32_t>& sourceTriangles, const MeshletRefitSettings& settings,
		RefitSourceRaster& out);

	/**
	* shared(null 可)= 上の共有ラスタ。null ならこの呼び出しの中で sourceTriangles を描く(グループごと)。depthTolerance = 共有ラスタの対応の
	* 深度の許容差(world。これと settings.depthTolerancePixels × 画素の大きい方)。
	*/
	[[nodiscard]] RefitStats RefitWedgeNormals(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
		const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices, const MeshletRefitSettings& settings,
		std::vector<uint32_t>* appendedFrom = nullptr, const RefitSourceRaster* shared = nullptr, float depthTolerance = 0.0f);
}
