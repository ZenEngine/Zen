#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <ZnAsset/AssetFile.h>      // BulkChunkRef(ページ本体の CAS チャンク参照)
#include <ZnAsset/ProductBlob.h>
#include <ZnMeshCook/CollisionPolicy.h> // CollisionDefaultPolicy / kMeshProductFlag*(Collision.md)
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <ZnMesh/MeshTypes.h> // MeshValidationIssue(cook 入口の診断)
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace zen
{
	class MeshDescriptor;

	/**
	* 描画用頂点(インターリーブ, 48B)。bindless vertex-pulling で読む。
	* tangent = MikkTSpace 接線(xyz)+ handedness(w = ±1)。w == 0 は「接線なし」
	* (UV 無しメッシュ/スキンドの cook 産物)で、シェーダは cotangent frame へフォールバックする。
	*/
	struct StaticMeshVertex final
	{
		float position[3];
		float normal[3];
		float uv[2];
		float tangent[4];
	};
	static_assert(sizeof(StaticMeshVertex) == 48);

	/**
	* 追加の頂点属性(vertices と同じ index の並列ストリーム。Docs/Design/VertexColorUv1.md §2.1)。
	* 持つ属性は RenderMeshData::vertexAttributeFlags(kMeshVertexAttribute*)が表し、持たない属性の欄は既定値
	* (UV1 = 0・色 = 白)。CPU/製品は 12B、GPU へは 8B(色 RGBA8 + UV1 half2)に詰めて上げる(UV0 と同じ考え方)。
	*/
	struct StaticMeshVertexAttributes final
	{
		float uv1[2]{ 0.0f, 0.0f };
		uint8_t color0[4]{ 255, 255, 255, 255 }; // RGBA8 UNORM(リニア)
	};
	static_assert(sizeof(StaticMeshVertexAttributes) == 12);

	/** 追加属性のビット(RenderMeshData::vertexAttributeFlags・GPU の頂点ヘッダ +24 と同じ値)。 */
	inline constexpr uint32_t kMeshVertexAttributeColor0{ 1u << 0 };
	inline constexpr uint32_t kMeshVertexAttributeUv1{ 1u << 1 };
	inline constexpr uint32_t kMeshVertexAttributeAll{ kMeshVertexAttributeColor0 | kMeshVertexAttributeUv1 };

	/**
	* マテリアルスロット単位の描画範囲。product 宣言と CPU/GPU ランタイム型の**共用型**
	* (StaticMeshMeshletLod も同様。改名は kVersion 昇版=全 mesh 再 import になるためしない)。
	*/
	ZNSTRUCT(Product)
	struct StaticMeshSubMesh final
	{
		ZNPROPERTY(Field = 1)
		uint32_t firstIndex{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t indexCount{ 0 };

		ZNPROPERTY(Field = 3)
		uint32_t materialSlot{ 0 };
	};

	/** simple コリジョンの凸包 1 個の点/インデックス範囲(collisionHullPoints / collisionHullIndices 内)。 */
	ZNSTRUCT(Product)
	struct CollisionHullRange final
	{
		ZNPROPERTY(Field = 1)
		uint32_t pointOffset{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t pointCount{ 0 };

		/** ワイヤ可視化用の三角形リスト範囲(index はハルローカル 0..pointCount-1。物理は点だけを使う)。 */
		ZNPROPERTY(Field = 3)
		uint32_t indexOffset{ 0 };

		ZNPROPERTY(Field = 4)
		uint32_t indexCount{ 0 };
	};

	/** 凸包の点(メッシュローカル空間)。 */
	ZNSTRUCT(Product)
	struct CollisionHullPoint final
	{
		ZNPROPERTY(Field = 1) float x{ 0.0f };
		ZNPROPERTY(Field = 2) float y{ 0.0f };
		ZNPROPERTY(Field = 3) float z{ 0.0f };
	};

	// メッシュレットの上限(GPU 側シェーダのデコードと共有する契約)。
	// 三角形は meshoptimizer の制約で 4 の倍数であること。ローカル頂点 index は 0..63 = u8 に収まる。
	// 128v/128t: 三角形 index は VisBuffer payload の 7bit(0..127)にちょうど収まる最大サイズ。
	// 64v/124t からの引き上げは DAG の深さ/収束と粗 LOD の fill rate を改善する
	// (Bevy 0.15 実測: 大クラスタ化で DAG 段数が理論値に到達・粗段 fill 20→76%。Capcom も 128t 採用)。
	inline constexpr uint32_t kMeshletMaxVertices{ 128 };
	inline constexpr uint32_t kMeshletMaxTriangles{ 128 };

	/** メッシュレット 1 個(32B・GPU セクションへ 1:1 でアップロードする)。bounds はメッシュローカル空間。 */
	struct StaticMeshMeshlet final
	{
		float center[3];
		float radius;
		uint32_t coneAxisCutoff; // s8 axis.x | axis.y<<8 | axis.z<<16 | cutoff<<24(backface cone)
		uint32_t vertexOffset;   // meshletVertices への要素 offset
		uint32_t triangleOffset; // meshletTriangles への要素 offset
		uint32_t counts;         // vertexCount | triCount<<8 | materialSlot<<16
	};
	// GPU セクションへ memcpy 1:1(bulk チャンク)。フィールド追加はレイアウト契約の変更=schema 昇版。
	static_assert(sizeof(StaticMeshMeshlet) == 32);

	/**
	* LOD 1 段ぶんのメッシュレット範囲(フラット配列 <see cref="RenderMeshData::meshlets"/> 内)。
	* LOD0 = 原メッシュ(error 0)。error はメッシュローカル空間の累積簡約誤差で、段が進むほど単調増加
	* (ランタイムがスクリーン空間誤差で LOD を選ぶための量)。
	*/
	ZNSTRUCT(Product)
	struct StaticMeshMeshletLod final
	{
		ZNPROPERTY(Field = 1)
		uint32_t meshletOffset{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t meshletCount{ 0 };

		ZNPROPERTY(Field = 3)
		float error{ 0.0f };
	};
	// GPU セクションへ memcpy 1:1(meshlet バッファの LOD テーブル区画)。
	static_assert(sizeof(StaticMeshMeshletLod) == 12);

	/**
	* クラスタ DAG の品質メトリクス(cook 産物から算出。テスト/METIS 要否判定の実測用)。
	* v3 の DAG は meshletLods が LOD0 単一エントリで、粗クラスタは meshlets 末尾に追記される
	* (レベル表は持たない)ため、深さではなく **DAG 構造そのもの**で品質を測る:
	*  - rootClusterCount: 親を持たないクラスタ数。完全収束 = サブメッシュ数(各 1 本の木)。
	*    大きい = 簡約が早期停滞して鎖が細切れ(Bevy 0.16 が METIS で潰した症状)。
	*  - dagRatio: 追記された粗クラスタ数 / LOD0 数。半減を繰り返す理想 DAG は ≈1.0(幾何級数和)。
	*    0 に近い = 粗レベルがほぼ無い(遠景で LOD0 を描く羽目になる)。
	*  - tinyMeshletCount / coarseFillRate: 微小クラスタと粗クラスタの充填率(細切れの検出)。
	*/
	struct MeshletDagMetrics final
	{
		uint32_t lod0MeshletCount{ 0 };
		uint32_t dagMeshletCount{ 0 };   // LOD0 より後に追記された粗クラスタ数
		uint32_t rootClusterCount{ 0 };  // parentError=∞(親なし)。理想 = サブメッシュ数
		uint32_t tinyMeshletCount{ 0 };  // 三角形 16 未満のクラスタ数(全体)
		float dagRatio{ 0.0f };          // dag / lod0(理想 ≈ 1.0)
		float lod0FillRate{ 0.0f };      // LOD0 の 三角形数/kMeshletMaxTriangles 平均
		float coarseFillRate{ 0.0f };    // 追記(粗)クラスタの同平均
	};
	struct RenderMeshData; // 後方定義(cook 産物コンテナ)
	[[nodiscard]] MeshletDagMetrics ComputeMeshletDagMetrics(const RenderMeshData& mesh);

	/**
	* sloppy 簡約への退避の採用判定(MeshletCookQuality.md §3)。input(グループの三角形)と candidate(sloppy の結果)を位置で同一視した
	* 辺の使用回数で比べ、両方が辺多様体(どの辺も 2 回以下)で、外周(1 回しか使われない辺の集合)が完全に一致するときだけ true。
	* positionRemap は頂点 → 位置の代表 index(meshopt_generatePositionRemap)。BuildMeshlets が使う判定そのもの(テストが負例を直接当てる)。
	*/
	[[nodiscard]] bool SloppyCandidateKeepsBoundary(const std::vector<uint32_t>& input, const std::vector<uint32_t>& candidate,
		const std::vector<uint32_t>& positionRemap);

	/**
	* sloppy 簡約への退避(MeshletCookQuality.md §3)を index 列に直接掛ける(テスト用。BuildMeshlets が使う関数そのもの = 止まるグループを
	* DAG で作らなくても退避の本体を検査できる)。lock = 頂点ごとの meshopt_SimplifyVertex_Lock(短ければ残りは 0)、openBorder = 位置の代表ごとの
	* 「メッシュの開いた縁の上」の印(短ければ残りは 0。どちらも sloppy では動かない)。返り値 = 採用した結果(空 = 入力が辺多様体でない /
	* 結果の外周が入力と違う / 結果が辺多様体でない = 採用しない)。outError(null 可)= 誤差(絶対値 × 2。採用しなければ 0)。
	*/
	[[nodiscard]] std::vector<uint32_t> SimplifySloppyIndices(const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& openBorder,
		size_t targetIndexCount, float* outError);

	/**
	* 三角形列 from の標本点(頂点・辺の中点・重心)から三角形列 to の面までの距離の最大(片方向。MeshletCookQuality.md §7 の診断用)。
	* 「標本上の最大距離」で上界ではない。index はどちらも mesh.vertices を指す。どちらかが空なら 0。
	*/
	[[nodiscard]] float MaxSampleDistanceToSurface(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const std::vector<uint32_t>& to);

	/**
	* MeshletLodErrorSource::Lod0Sampled の段の誤差(MeshletCookQuality.md §24。テストと診断用の入口)。三角形列 output と lod0 の両方向の標本誤差の
	* 方向ごとの分位(quantile ≥ 1 = 最大)の大きい方。標本点の誤差 = 相手の面までの距離 + normalScale × 出力の三角形の平均辺長 × tan(法線の角度差)
	* (相手の三角形ごとの最小。角度は 75° で頭打ち)。lod0 側の標本は lod0MaxTriangles 枚以下に等間隔で間引く(0 = 全部)。どちらかが空なら 0。
	*/
	[[nodiscard]] float MeshletLod0SampleError(const RenderMeshData& mesh, const std::vector<uint32_t>& lod0, const std::vector<uint32_t>& output,
		size_t lod0MaxTriangles, float quantile, float normalScale);

	/**
	* 不連続線の種類(MeshletBoundaryPricing.md D2')。ビット。材質の境界(段階 2)は将来ここに足す。
	*/
	enum MeshDiscontinuityKind : uint32_t
	{
		kMeshDiscontinuityUv0 = 1u << 0,
		kMeshDiscontinuityColor = 1u << 1,
		kMeshDiscontinuityUv1 = 1u << 2,
	};
	/** 位置で同一視した不連続の辺(a < b = 位置の代表 index)と、その辺で不連続な属性の種類(kMeshDiscontinuity* の OR)。 */
	struct MeshDiscontinuityEdge final
	{
		uint32_t a{ 0 };
		uint32_t b{ 0 };
		uint32_t kinds{ 0 };
	};
	/**
	* 三角形列の不連続の辺(MeshletBoundaryPricing.md D2')。位置で同一視した辺のうち、それを共有する三角形(3 枚以上 = 表裏・T 字も含む)の
	* どれか 2 枚が、その辺の端点で参照する wedge の UV0 / 色 / UV1(色と UV1 は vertexAttributeFlags が立っているときだけ)のどれかで違う辺。
	* 集合として決めるので走査順に依らない。開いた縁(1 枚しか使わない辺)は対象外。昇順(a, b)で返す。positionRemap は頂点 → 位置の代表 index。
	*/
	[[nodiscard]] std::vector<MeshDiscontinuityEdge> DiscontinuityEdges(const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
		const std::vector<uint32_t>& positionRemap);
	/**
	* 不連続線のずれ(MeshletBoundaryPricing.md D2'。段の誤差の下限)。種類ごとに、端点(位置の代表)を共有する辺をつないだ連結成分を作り、
	* 入力の成分と出力の同種の成分を「端点を 1 つでも共有する」で対応させ、二方向の標本距離(成分の端点と辺の中点から相手の線分までの距離の最大)を取る。
	* 対応があれば頭打ちなし(動いた線のずれそのもの)。対応の無い入力の成分(消えた線)= その成分の半径(端点の重心からの最大距離 = PruneFreeComponents と
	* 同じ式)。対応の無い出力の成分(跳び)= 入力の同種の全ての辺までの距離の最大(入力に同種の辺が無ければ半径)。返り値 = 全種類・全成分・両方向の最大。
	* 「標本上の最大距離」で上界ではない。BuildMeshlets が使う量そのもの(テストは独立に自前で測る)。
	*/
	[[nodiscard]] float DiscontinuityDeviation(const RenderMeshData& mesh, const std::vector<MeshDiscontinuityEdge>& input,
		const std::vector<MeshDiscontinuityEdge>& output);

	/**
	* QEM 簡約(MeshletCookQuality.md §8)を index 列に直接掛ける(診断用。cook は BuildMeshlets 経由)。動いた頂点は mesh.vertices の末尾へ足し、
	* positionRemap を同じ長さへ伸ばす。weights は属性の重み(法線 3・UV0 2・[色 4]・[UV1 2])。lock は頂点ごとの meshopt_SimplifyVertex_*。
	* 返り値 = 出力の index 列。outError に行った縮約の二次誤差の最大の平方根。
	*/
	[[nodiscard]] std::vector<uint32_t> SimplifyQuadricIndices(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices, const std::vector<float>& weights,
		size_t targetIndexCount, float* outError);


	/**
	* DAG の分割グループ 1 つ(cook 専用。書き出さない。Docs/Design/MeshStreaming.md §3)。
	* members = まとめて簡約したクラスタ(この段のクラスタ。前の段で簡約が進まず持ち越したクラスタも含みうる)、
	* generated = 簡約・再クラスタ化してできた 1 段粗いクラスタ(= members の parent* と generated の lod* は同じ誤差球)。
	* 簡約が進まず親を作れなかったグループは記録せず、その members を次の段へ持ち越す。最後の段まで親が付かなかった
	* クラスタが根(parentError が FLT_MAX)。
	*/
	struct MeshletDagGroup final
	{
		uint32_t level{ 0 };               // members の段(LOD0 のクラスタをまとめたグループ = 0)
		std::vector<uint32_t> members{};   // meshlets[] の index
		std::vector<uint32_t> generated{}; // meshlets[] の index(members の親)
		float error{ 0.0f };               // generated の lodError(= members の parentError)
		float center[3]{ 0.0f, 0.0f, 0.0f };
		float radius{ 0.0f };
	};
	/** meshletGroup / meshletChildGroup の「無い」。 */
	inline constexpr uint32_t kNoMeshletDagGroup{ 0xFFFFFFFFu };

	/**
	* クラスタ LOD DAG のカル専用データ(48B・meshlets[] と同 index の並列配列)。**凍結契約の
	* StaticMeshMeshlet(32B) とは別に持つ**ことで、cook 済み resolve DXIL(32B レイアウトを読む)を
	* 壊さずに DAG 情報を足せる(resolve/raster はこの配列を読まない)。
	* - lodCenter/lodRadius/lodError = このクラスタが属するグループの誤差球(グループ内の全クラスタで共有 =
	*   境界で cut が一致 → 亀裂なし)。lodError はメッシュローカル空間の絶対簡約誤差。
	* - parentCenter/parentRadius/parentError = 1 段粗いグループ(最粗クラスタは parentError = FLT_MAX)。
	* ランタイムの cut: 投影誤差(lod) <= 閾値 && 投影誤差(parent) > 閾値 のクラスタを描く。
	*/
	struct MeshletCullInfo final
	{
		float lodCenter[3]{ 0.0f, 0.0f, 0.0f };
		float lodRadius{ 0.0f };
		float lodError{ 0.0f };
		float parentCenter[3]{ 0.0f, 0.0f, 0.0f };
		float parentRadius{ 0.0f };
		float parentError{ 0.0f };
		float _pad0{ 0.0f };
		float _pad1{ 0.0f };
	};
	/**
	* 植生頂点ストリーム(Foliage.md M3。頂点 index 並列 8B。エンジン側の風 = ZnShaders.Scene.FoliageWind が読む)。
	* pivotOffsetHalf = 要素重心 - 頂点位置(half3。葉は自分の重心、幹/枝は 0)。phase = 要素ごとの 0..255。
	* kind = 0 幹/枝(連結面)/ 1 葉(小さな非連結要素・統合四角形)。集合体 cook(aggregateGeometry)だけが生成。
	*/
	struct FoliageVertexData final
	{
		uint16_t pivotOffsetHalf[3]{ 0, 0, 0 };
		uint8_t phase{ 0 };
		uint8_t kind{ 0 };
	};
	static_assert(sizeof(FoliageVertexData) == 8);

	// GPU セクションへ memcpy 1:1(meshlet バッファの cull-info 区画)。
	static_assert(sizeof(MeshletCullInfo) == 48);

	/**
	* クラスタの遮蔽の箱(8 B・meshlets[] と同じ index の並列配列。Docs/Design/RenderPipeline.md §2-1-h「クラスタの箱による遮蔽の判定」)。
	* 量子化後の頂点(GPU が描く位置)のローカル AABB を、そのクラスタの描画の球(StaticMeshMeshlet の center c / radius r)の外接立方体
	* [c − r, c + r] を各軸 255 等分した格子へ外向きに丸めた u8 × 6。復号 = c + r·(q·(2/255) − 1)(GPU の MeshletCullMath と同じ式)。
	* minXyzMaxX = minX | minY << 8 | minZ << 16 | maxX << 24、maxYz = maxY | maxZ << 8(上位 16 bit は 0 = 予約)。
	* minX > maxX = 箱なし(格子で頂点を包めない。カリングは球だけで判定する)。遮蔽の判定だけが読む(LOD 選択・視錐台は球のまま)。
	*/
	struct MeshletOcclusionBox final
	{
		uint32_t minXyzMaxX{ 0xFFu };
		uint32_t maxYz{ 0u };
	};
	// GPU セクションへ memcpy 1:1(meshlet バッファのストリーミングヘッダの直後)。
	static_assert(sizeof(MeshletOcclusionBox) == 8);
	/** 箱なしの印(minX = 255 > maxX = 0)。 */
	inline constexpr MeshletOcclusionBox kMeshletNoOcclusionBox{ 0xFFu, 0u };

	/**
	* クラスタの箱を作る(cook と テスト)。points = クラスタの頂点の位置(量子化後 = GPU が描く位置)、center / radius = 描画の球。
	* 復号した箱(DecodeMeshletOcclusionBox)が全点を含むように外向きに丸める(float の同じ式で確かめ、足りない軸は 1 段外へ)。
	* 端の段でも含めない点がある(球の外)・点が無い・値が有限でないときは kMeshletNoOcclusionBox。
	*/
	[[nodiscard]] MeshletOcclusionBox BuildMeshletOcclusionBox(const float center[3], float radius, Span<const float> pointsXyz);
	/** 箱の復号(GPU の DecodeClusterBox と同じ式。GPU はさらに r·2^-12 外へ広げる)。箱なしなら false。 */
	[[nodiscard]] bool DecodeMeshletOcclusionBox(const float center[3], float radius, const MeshletOcclusionBox& box,
		float outMin[3], float outMax[3]);

	/**
	* 階層カリングの木のノード(48 B。Docs/Design/MeshletHierarchyCull.md §2.1 / §8.1)。幅優先で番号を振り、子は
	* [firstChild, firstChild + childCount) に連続して並ぶ(段のカーネルがレーン = 子で読む)。葉 = 1 グループ(memberCount > 0。球 = members の parent 球、
	* maxParentError = members の parentError、minSelfError = members の lodError の最小)。内部ノード = memberCount 0、
	* 球は子の球を全部包み、maxParentError は子の最大・minSelfError は子の最小。球は members の LOD 球も包む(グループの球の作り方)。
	* 根のクラスタ(グループに属さない)は最後の木 = maxParentError = FLT_MAX の葉 1 枚(常に残る)。
	* 形式の版 3: 葉の球は members の**描画の球**(StaticMeshMeshlet の bounds)も包む = ノードの球の外にある平面・寄与の判定で
	* 枝を捨てても、平らな判定(クラスタの描画の球)で落ちるクラスタしか捨てない(§8.1)。
	*/
	struct MeshletHierarchyNode final
	{
		float center[3]{ 0.0f, 0.0f, 0.0f };
		float radius{ 0.0f };
		float maxParentError{ 0.0f };
		float minSelfError{ 0.0f }; // 下のクラスタの lodError の最小(これの投影の下限が閾値を超えたら下は全部粗すぎる)
		uint32_t firstChild{ 0 };   // 子の先頭(内部ノード。幅優先なので自分より後ろ)
		uint32_t childCount{ 0 };   // 子の数(葉 = 0)
		uint32_t memberOffset{ 0 };
		uint32_t memberCount{ 0 };
		uint32_t _pad[2]{ 0, 0 };
	};
	static_assert(sizeof(MeshletHierarchyNode) == 48);
	/**
	* 階層カリングの木の詰め方(uint の列。GPU へ 1:1 でコピーしてカリングのシェーダが読む)。
	* [0] = 木の数 L(DAG の段ごと + 根のクラスタの葉)、[1] = ノード数 N、[2] = メンバー数 M、[3] = 形式の版(kFormatVersion)、[4 .. 4+L] = 段ごとの木の根のノード番号(最後 = N)、
	* 16 B 境界まで 0、ノード N × 8 語、メンバー一覧 M 語(クラスタ番号。全クラスタちょうど 1 回)。
	*/
	namespace meshlet_hierarchy
	{
		inline constexpr uint32_t kHeaderWords{ 4 };
		inline constexpr uint32_t kNodeWords{ 12 };
		inline constexpr uint32_t kFormatVersion{ 4 }; // 2 = 48 B のノード(minSelfError 付き)、3 = 葉の球が描画の球も包む(§8)、4 = 子が連続(幅優先)
		/** 木の数の上限(走査のシェーダが段の生存をグループ共有メモリ 32 語で持つ。DAG は最大 12 段 + 根の葉)。 */
		inline constexpr uint32_t kMaxTrees{ 32 };
		/** 木の深さの上限(根 = 0。段ごとの走査の段数 = 深さ + 1 ≤ 15 < シェーダの kHierarchyMaxLevels 16。8 分木なら 8^14 ノード = 実質無制限)。 */
		inline constexpr uint32_t kMaxDepth{ 14 };
		/** 子の数の上限(段のカーネルは 8 レーン = 1 件でレーン = 子。超えた子は読まれない = ロード時の検証が拒否する)。 */
		inline constexpr uint32_t kMaxChildren{ 8 };
		/** ノード列の先頭(語)。 */
		[[nodiscard]] constexpr uint32_t NodesWordOffset(const uint32_t levelCount) noexcept
		{
			return (kHeaderWords + levelCount + 1u + 3u) & ~3u;
		}
	}

	/**
	* 階層カリングの木(meshlet_hierarchy の詰め方)の不変条件を検証する(ロード時とテスト。MeshletHierarchyCull.md §4):
	* 大きさ、段の木の範囲、子が自分より後ろに連続して重ならない(全ノードの親がちょうど 1 つ)、内部ノードの球が子を包み誤差が子の最大以上、
	* 葉のメンバーが全クラスタちょうど 1 回。
	* cullInfo(クラスタ番号並列。空 = 省く)を渡すと葉とメンバーの対応も見る: 根のクラスタの葉(誤差 = FLT_MAX)のメンバーは
	* 親が無い、それ以外の葉のメンバーは parentError ≤ 葉の誤差で、parent 球が葉の球に入る(= 葉を捨ててもメンバーは切り口に入らない)。
	* meshlets(クラスタ番号並列。空 = 省く)を渡すと、葉の球がメンバーの描画の球を包むことも見る(形式の版 3 の契約)。深さは kMaxDepth 以下。
	* 崩れていれば false と理由(静的な文字列)。
	*/
	[[nodiscard]] bool ValidateMeshletHierarchy(Span<const uint32_t> words, uint32_t clusterCount, const char** outReason = nullptr,
		Span<const MeshletCullInfo> cullInfo = {}, Span<const StaticMeshMeshlet> meshlets = {});
	/** 木の最大の深さ(根 = 0。葉だけの森は 0)。検証に通った詰め方を渡すこと(空・壊れた詰め方は 0)。 */
	[[nodiscard]] uint32_t MeshletHierarchyDepth(Span<const uint32_t> words);
	/** 木のメンバー(クラスタ番号)を振り直す(ページ化でクラスタの番号が変わるとき。newIndexOfOld[旧] = 新)。 */
	void RemapMeshletHierarchyMembers(std::vector<uint32_t>& words, Span<const uint32_t> newIndexOfOld);

	//--- メッシュのページストリーミング(Docs/Design/MeshStreaming.md §4)---
	/** ページの最大バイト数(= ページプールのスロットの大きさ)。 */
	inline constexpr uint32_t kMeshStreamingPageBytes{ 64u * 1024u };
	/** 根の予算の既定(根ブロックのクラスタデータ部の上限。ヘッダ・カリング情報は数えない)。 */
	inline constexpr uint32_t kMeshStreamingDefaultRootBudgetBytes{ 64u * 1024u };
	/** ページ番号の「無い」(根にある / 子が無い)。MeshletCullInfo の _pad0 / _pad1 に入る。 */
	inline constexpr uint32_t kMeshStreamingNoPage{ 0xFFFFFFFFu };
	/** ストリーミングヘッダ(根ブロック内・16 B)の flags: bit0 = ページ化メッシュ。 */
	inline constexpr uint32_t kMeshStreamingHeaderFlagPaged{ 1u << 0 };
	/**
	* flags bit1 = ヘッダの直後にクラスタの遮蔽の箱(MeshletOcclusionBox × クラスタ数)がある。ページ化は cook が根ブロックに立て
	* (clusterDataOffset = streamHeaderOffset + 16 + MeshletOcclusionBoxSectionBytes)、非ページ化は StaticMeshRenderResource が GPU バッファに立てる。
	*/
	inline constexpr uint32_t kMeshStreamingHeaderFlagClusterBoxes{ 1u << 1 };
	/** 根ブロックの箱の区画の byte 数(クラスタ数 × 8 を 16 B 境界へ)。 */
	[[nodiscard]] constexpr uint64_t MeshletOcclusionBoxSectionBytes(const uint32_t clusterCount) noexcept
	{
		return (uint64_t{ clusterCount } * 8u + 15u) & ~uint64_t{ 15u };
	}

	/** ページ 1 つの表(product の payload に載る)。 */
	ZNSTRUCT(Product)
	struct MeshStreamingPage final
	{
		ZNPROPERTY(Field = 1) uint32_t dataOffset{ 0 };       // ページ本体(全ページ連結)の中の byte 位置(16 B 境界)
		ZNPROPERTY(Field = 2) uint32_t dataSize{ 0 };         // byte 数(<= kMeshStreamingPageBytes)
		ZNPROPERTY(Field = 3) uint32_t firstCluster{ 0 };     // このページのクラスタ(クラスタ番号は連続)
		ZNPROPERTY(Field = 4) uint32_t clusterCount{ 0 };
		ZNPROPERTY(Field = 5) uint32_t vertexRefCount{ 0 };   // 頂点参照 u32 の数(ページ先頭から)
		ZNPROPERTY(Field = 6) uint32_t triangleCount{ 0 };    // 三角形 u32 の数(頂点参照の直後)
		ZNPROPERTY(Field = 7) uint32_t vertexDataOffset{ 0 }; // ページ先頭から頂点(16 B)の区画までの byte 数(16 B 境界)
		ZNPROPERTY(Field = 8) uint32_t vertexCount{ 0 };
		ZNPROPERTY(Field = 9) uint32_t firstDependency{ 0 };  // dependencies の範囲(このページが常駐するのに要る、より粗いページ)
		ZNPROPERTY(Field = 10) uint32_t dependencyCount{ 0 };
	};

	/** 根ブロック内の区画の位置(byte。根ブロックの先頭から)。 */
	ZNSTRUCT(Product)
	struct MeshStreamingRootLayout final
	{
		ZNPROPERTY(Field = 1) uint32_t meshletViewOffset{ 0 };  // クラスタヘッダの先頭(= メッシュレット SRV の先頭。32)
		ZNPROPERTY(Field = 2) uint32_t lodsOffset{ 0 };
		ZNPROPERTY(Field = 3) uint32_t cullInfoOffset{ 0 };
		ZNPROPERTY(Field = 4) uint32_t streamHeaderOffset{ 0 };
		ZNPROPERTY(Field = 5) uint32_t clusterDataOffset{ 0 };  // 根の集合のクラスタデータ(頂点参照 → 三角形)
		ZNPROPERTY(Field = 6) uint32_t vertexDataOffset{ 0 };   // 根の集合の頂点(16 B 境界)
		ZNPROPERTY(Field = 7) uint32_t vertexCount{ 0 };
	};

	/** ランタイム描画に必要な最小メッシュ(MeshDescriptor を flatten したもの)。 */
	struct RenderMeshData final
	{
		std::vector<StaticMeshVertex> vertices;
		std::vector<uint32_t> indices;
		std::vector<StaticMeshSubMesh> subMeshes;
		Vector3f boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f boundsMax{ 0.0f, 0.0f, 0.0f };

		// メッシュレット(schema v2。空 = v1 レガシー描画へフォールバック)。全 LOD を単一フラット配列に
		// 連結し、meshletLods が LOD 毎の範囲を指す。index はどの LOD も同じ vertices を参照する
		// (簡約は index の付け替えのみ=頂点バッファは 1 本)。
		std::vector<StaticMeshMeshlet> meshlets;
		std::vector<uint32_t> meshletVertices;   // meshlet ローカル → vertices の index
		std::vector<uint32_t> meshletTriangles;  // 1 uint = i0 | i1<<8 | i2<<16(meshlet ローカル 0..63)
		std::vector<StaticMeshMeshletLod> meshletLods; // 先頭が LOD0。1 段のみ = 簡約が収束しないメッシュ
		// クラスタ LOD DAG(schema v3)。meshlets[] と同 index の並列カル専用配列(空 = DAG 無し)。
		std::vector<MeshletCullInfo> meshletCullInfo;
		// クラスタの遮蔽の箱(meshlets[] と同 index。空 = 箱なし = 遮蔽は球だけ)。FinalizeMeshletBoundsForQuantization が DAG を持つメッシュに作る。
		std::vector<MeshletOcclusionBox> meshletBoxes;
		// 植生頂点ストリーム(vertices と同 index。空 = 植生でない)。BuildMeshlets(aggregateGeometry) が生成。
		std::vector<FoliageVertexData> foliageVertices;
		// 追加の頂点属性(vertices と同 index。空 = 持たない。VertexColorUv1.md)。flags が 0 なら空。
		std::vector<StaticMeshVertexAttributes> vertexAttributes;
		uint32_t vertexAttributeFlags{ 0 }; // kMeshVertexAttribute*
		// DAG のグループ構造(**cook 専用**。書き出さない。ページ化の入力 = MeshStreaming.md §4)。BuildMeshlets が生成。
		// meshletGroup[m] = m が members に居る分割グループ(kNoMeshletDagGroup = 根クラスタ)、
		// meshletChildGroup[m] = m を generated に持つグループ(kNoMeshletDagGroup = LOD0)。どちらも meshlets と同じ長さ。
		std::vector<MeshletDagGroup> dagGroups;
		std::vector<uint32_t> meshletGroup;
		std::vector<uint32_t> meshletChildGroup;
		// 階層カリングの木(meshlet_hierarchy の詰め方。空 = 木なし)。BuildMeshlets が作り、ページ化は番号を振り直す。
		std::vector<uint32_t> meshletHierarchy;
		// meshletSubMesh[m] = m を作ったサブメッシュの番号(subMeshes の index。materialSlot は重複しうるので別に持つ)。
		std::vector<uint32_t> meshletSubMesh;

		// slot 順の既定マテリアル(cook 引数由来=C# StaticMeshAsset.Materials の永続順。index=materialSlot)。
		std::vector<Guid> defaultMaterials;

		// simple コリジョン凸包(cook 引数由来=C# StaticMeshAsset.CollisionHulls。空 = 未生成)。
		std::vector<CollisionHullRange> collisionHulls;
		std::vector<CollisionHullPoint> collisionHullPoints;
		std::vector<uint32_t> collisionHullIndices;
		uint32_t collisionFlags{ 0 }; // kCollisionFlag*

		// complex コリジョン(位置のみ weld した専用トライメッシュ。cook が UseComplexAsSimple の
		// ときだけ生成する)。物理/可視化はこれを読む=レンダー頂点 CPU は GPU 化後に evict できる。
		std::vector<CollisionHullPoint> complexPositions;
		std::vector<uint32_t> complexIndices;

		// 既定コリジョン方針(cook 引数由来=C# StaticMeshAsset.CollisionDefault。Collision.md §3-1)。
		uint32_t collisionDefault{ static_cast<uint32_t>(CollisionDefaultPolicy::Auto) };

		/** 全フィールドへの非所有 view(GPU 化・読み専用消費はこちらを渡す)。 */
		[[nodiscard]] struct RenderMeshView View() const noexcept;
	};

	/**
	* 物理 bulk(凸包点列・complex 位置/index)+ フラグ + 既定方針の内容ハッシュ(64bit FNV-1a)。
	* 形状キャッシュの世代キー(Collision.md §3-3-a): 凸包を作り直せば必ず変わる。CAS 用の 32B
	* ContentHash ではない(ChunkId=ContentHash が入ったらそちらへ寄せる)。
	*/
	[[nodiscard]] uint64_t ComputeCollisionHash(const RenderMeshData& mesh) noexcept;

	/**
	* ページ化メッシュの view(MeshStreaming.md §4.7)。paged == false なら中身は空。
	* 根ブロックと代用形状は描画グループ(GPU に置いたら CPU は解放してよい)。ページ本体は読まない(ストリーマが範囲で読む)。
	*/
	struct MeshStreamingView final
	{
		bool paged{ false };
		Span<const std::byte> rootBlock{};
		MeshStreamingRootLayout root{};
		Span<const MeshStreamingPage> pages{};
		Span<const uint32_t> dependencies{};
		Span<const MeshletOcclusionBox> clusterBoxes{};     // 根ブロックの箱の区画(新しいクラスタ番号の順。空 = 箱なし = 古い cook)
		Span<const uint32_t> fallbackIndices{};            // 頂点 SRV(根ブロックの先頭)から数えた頂点番号
		Span<const StaticMeshSubMesh> fallbackRanges{};    // 代用形状の submesh 範囲(subMeshes と同じ番号・並び)
		uint32_t clusterCount{ 0 };
		uint32_t rootClusterCount{ 0 };
		uint32_t fallbackVertexCount{ 0 };
		uint64_t pageDataSize{ 0 };                        // ページ本体(全ページ連結)の byte 数
		Vector3f positionBias{ 0.0f, 0.0f, 0.0f };         // 頂点の量子化(根ブロックの頂点ヘッダと同じ値)
		float positionStep{ 0.0f };
		uint32_t lod0VertexCount{ 0 };                     // 統計用(元メッシュの頂点数・三角形数)
		uint32_t lod0TriangleCount{ 0 };
	};

	/**
	* RenderMeshData と同形の**非所有 view**。ランタイムのロード経路(LoadedRenderMesh)は
	* cooked バイト列を保持したままこの view を開くだけで、要素コピーをしない。
	* cook/テスト経路は RenderMeshData::View() で同じ型に落ちる=GPU 化の入口はこの 1 本。
	*/
	struct RenderMeshView final
	{
		Span<const StaticMeshVertex> vertices{};
		Span<const uint32_t> indices{};
		Span<const StaticMeshSubMesh> subMeshes{};
		Vector3f boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f boundsMax{ 0.0f, 0.0f, 0.0f };
		Span<const StaticMeshMeshlet> meshlets{};
		Span<const uint32_t> meshletVertices{};
		Span<const uint32_t> meshletTriangles{};
		Span<const StaticMeshMeshletLod> meshletLods{};
		Span<const MeshletCullInfo> meshletCullInfo{};
		Span<const MeshletOcclusionBox> meshletBoxes{}; // クラスタの遮蔽の箱(非ページ化。空 = 箱なし。ページ化は streaming.clusterBoxes)
		Span<const uint32_t> meshletHierarchy{}; // 階層カリングの木(meshlet_hierarchy の詰め方。空 = 木なし)
		Span<const FoliageVertexData> foliage{}; // 頂点 index 並列(空 = 植生でない)
		Span<const StaticMeshVertexAttributes> vertexAttributes{}; // 頂点 index 並列(空 = 持たない)
		uint32_t vertexAttributeFlags{ 0 }; // kMeshVertexAttribute*(bulk を evict した後も真)
		Span<const Guid> defaultMaterials{};
		Span<const float> subMeshUvDensity{}; // MeshProduct::subMeshUvDensity(空 = 不明)
		Span<const CollisionHullRange> collisionHulls{};
		Span<const CollisionHullPoint> collisionHullPoints{};
		Span<const uint32_t> collisionHullIndices{};
		uint32_t collisionFlags{ 0 }; // kCollisionFlag*
		Span<const CollisionHullPoint> complexPositions{};
		Span<const uint32_t> complexIndices{};
		uint32_t collisionDefault{ static_cast<uint32_t>(CollisionDefaultPolicy::Auto) }; // CollisionDefaultPolicy
		uint64_t collisionHash{ 0 }; // ComputeCollisionHash(形状キャッシュの世代キー)
		// cook が焼いた物理データの有無(**物理 bulk を evict した後も真**。span の空とは区別する)。
		bool hasHullPoints{ false };
		bool hasComplexCollision{ false };
		/**
		* 描画データを持つか(false = Server profile の strip 済み product。頂点/index/meshlet/植生が空で、
		* bounds・subMeshes・既定マテリアル・物理だけ有効。ブリッジは GPU 化しない)。
		*/
		bool hasRenderData{ true };
		/** ページ化メッシュ(paged のとき vertices/indices/meshlet 群は空で、描画は streaming を使う)。 */
		MeshStreamingView streaming{};
	};

	/** bulk チャンクの行番号(WriteMeshAssetFile が焼く順。LoadedRenderMesh::bulk の添字と同じ)。 */
	namespace mesh_bulk
	{
		inline constexpr uint32_t kVertices{ 0 };
		inline constexpr uint32_t kIndices{ 1 };
		inline constexpr uint32_t kMeshlets{ 2 };
		inline constexpr uint32_t kMeshletVertices{ 3 };
		inline constexpr uint32_t kMeshletTriangles{ 4 };
		inline constexpr uint32_t kMeshletCullInfo{ 5 };
		inline constexpr uint32_t kComplexPositions{ 6 };
		inline constexpr uint32_t kComplexIndices{ 7 };
		inline constexpr uint32_t kFoliage{ 8 };
		inline constexpr uint32_t kCollisionHullPoints{ 9 };
		// ページ化メッシュ(MeshStreaming.md §4.7)。根ブロックと代用形状はロード時に読み、ページ本体は読まない。
		inline constexpr uint32_t kStreamingRoot{ 10 };
		inline constexpr uint32_t kStreamingFallbackIndices{ 11 };
		inline constexpr uint32_t kStreamingPages{ 12 };
		inline constexpr uint32_t kVertexAttributes{ 13 }; // 追加の頂点属性(VertexColorUv1.md §2.3)
		inline constexpr uint32_t kMeshletHierarchy{ 14 }; // 階層カリングの木(MeshletHierarchyCull.md §2.1)
		// クラスタの遮蔽の箱(非ページ化。RenderPipeline.md §2-1-h)。product に欄は無い(行番号で引く = 行の無い古い cook は箱なし。ProductVersion を変えない)。
		inline constexpr uint32_t kMeshletBoxes{ 15 };
		inline constexpr uint32_t kCount{ 16 };
		/** レンダー CPU グループ(GPU 化後に evict 可)。ページ本体は CPU に載らないので含めない。 */
		[[nodiscard]] constexpr bool IsRenderChunk(uint32_t index) noexcept
		{
			return index <= kMeshletCullInfo || index == kFoliage || index == kStreamingRoot || index == kStreamingFallbackIndices
				|| index == kVertexAttributes || index == kMeshletHierarchy || index == kMeshletBoxes;
		}
		/** 物理グループ(描画と独立に常駐/解放。Collision.md §3-2)。 */
		[[nodiscard]] constexpr bool IsPhysicsChunk(uint32_t index) noexcept
		{
			return index == kComplexPositions || index == kComplexIndices || index == kCollisionHullPoints;
		}
	}

	/**
	* ロード済み cooked メッシュ(所有バイト+view)。payload(ZPRB blob)と bulk チャンクの
	* バイト列を読み込んだまま保持し、view が型付きでそこを指す(unfreeze/要素コピー無し)。
	* ムーブしても中身のヒープは動かないため view は有効なまま。
	*
	* bulk は **描画グループ(0..5, 8)と物理グループ(6, 7, 9)** の 2 つを別々に常駐/解放できる
	* (Collision.md D2)。payload(subMeshes/ハル表/フラグ/既定方針)は常に常駐。
	*/
	struct LoadedRenderMesh final
	{
		ProductStorage payloadBlob;                      // ZPRB(メタ span の実体。所有=view の裏付け)
		std::array<std::vector<std::byte>, mesh_bulk::kCount> bulk{};
		RenderMeshView view{};
		/** ページ本体の CAS チャンク参照(ページ化メッシュのみ。ストリーマの読み出し元 = アセットの path と組で使う)。 */
		BulkChunkRef pageChunk{};
		bool renderResident{ false };  // 描画グループが常駐しているか(strip 済み product は常に false)
		bool physicsResident{ false }; // 物理グループが常駐しているか

		/** レンダー CPU bulk(描画グループ)を解放し view の該当 span を空にする(GPU 常駐後の residency)。 */
		void EvictRenderBulk() noexcept;
		/** 物理 bulk(凸包点列・complex)を解放し view の該当 span を空にする(ハル表は payload に残る)。 */
		void EvictPhysicsBulk() noexcept;
		/** 同一 cook 由来の fresh から描画グループだけ引き取る(EnsureCpuBulk の再取得。view の span も差し替える)。 */
		void AdoptRenderBulkFrom(LoadedRenderMesh& fresh) noexcept;
		/** 同上・物理グループ。 */
		void AdoptPhysicsBulkFrom(LoadedRenderMesh& fresh) noexcept;
	};

	// アセット型 ID は正典型名から導出する(ZnAsset/AssetTypeNames.h)。AssetTypeIds::kStaticMesh。

	/**
	* メッシュ product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手/読み手とも native(WriteMeshAssetFile=ProductBlobBuilder / ReadMeshAssetFile=ProductView)。
	* 大物(頂点/index/meshlet 配列)は blob に埋めず bulk チャンク参照。
	* レイアウト変更 = ProductVersion が変わり旧ファイルは Open 失敗 → 元ソース(FBX)から再 import。
	*/
	ZNSTRUCT(Product)
	struct MeshProduct final
	{
		ZNPROPERTY(Field = 1)
		uint32_t vertexCount{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t indexCount{ 0 };

		/** sizeof(StaticMeshVertex)。不一致 = 頂点レイアウト契約が違う(読み手が拒否)。 */
		ZNPROPERTY(Field = 3)
		uint32_t vertexStride{ 0 };

		// Field 6..9 は旧 boundsMin/Max の成分散らし(tombstone)。
		ZNPROPERTY(Field = 4)  Vector3f boundsMin{};
		ZNPROPERTY(Field = 5)  Vector3f boundsMax{};

		ZNPROPERTY(Field = 10)
		ProductSpan<StaticMeshSubMesh> subMeshes{};

		/** LOD 範囲テーブル(空 = meshlet 無し=レガシー描画へフォールバック)。 */
		ZNPROPERTY(Field = 11)
		ProductSpan<StaticMeshMeshletLod> meshletLods{};

		ZNPROPERTY(Field = 12) uint32_t meshletCount{ 0 };
		ZNPROPERTY(Field = 13) uint32_t meshletVertexCount{ 0 };
		ZNPROPERTY(Field = 14) uint32_t meshletTriangleCount{ 0 };
		ZNPROPERTY(Field = 15) uint32_t meshletCullInfoCount{ 0 };

		//--- bulk チャンク参照(BulkIndex 行番号)---
		ZNPROPERTY(Field = 16) uint32_t vertexChunk{ 0 };
		ZNPROPERTY(Field = 17) uint32_t indexChunk{ 0 };
		ZNPROPERTY(Field = 18) uint32_t meshletChunk{ 0 };
		ZNPROPERTY(Field = 19) uint32_t meshletVertexChunk{ 0 };
		ZNPROPERTY(Field = 20) uint32_t meshletTriangleChunk{ 0 };
		ZNPROPERTY(Field = 21) uint32_t meshletCullInfoChunk{ 0 };

		/** slot 順の既定マテリアル(永続 Materials 順。index = StaticMeshSubMesh.materialSlot)。 */
		ZNPROPERTY(Field = 22) ProductSpan<Guid> defaultMaterials{};

		//--- simple コリジョン(エディタ生成の凸包群。空 = 未生成=トライメッシュ複雑コリジョンのみ)---
		// ソース(C# StaticMeshAsset.CollisionHulls)が真実で、cook はここへ詰め替えるだけ。
		// ハル表(範囲)は小さいので payload 内 span。点列は物理 bulk(Field 34/35。描画と独立に常駐/解放)。
		// Field 24 = 旧 collisionHullPoints(payload 内 span)の tombstone。
		ZNPROPERTY(Field = 23) ProductSpan<CollisionHullRange> collisionHulls{};
		ZNPROPERTY(Field = 25) ProductSpan<uint32_t> collisionHullIndices{}; // ハルローカル三角形リスト(可視化用)

		/** コリジョン設定フラグ(kCollisionFlag*)。 */
		ZNPROPERTY(Field = 26) uint32_t collisionFlags{ 0 };

		//--- complex コリジョン(UseComplexAsSimple のときだけ cook が生成する専用トライメッシュ。
		//    位置 weld 済み=レンダー頂点より小さく、レンダー CPU の evict と独立に常駐する)---
		ZNPROPERTY(Field = 27) uint32_t complexPositionCount{ 0 };
		ZNPROPERTY(Field = 28) uint32_t complexIndexCount{ 0 };
		ZNPROPERTY(Field = 29) uint32_t complexPositionChunk{ 0 }; // BulkIndex 行番号(=6)
		ZNPROPERTY(Field = 30) uint32_t complexIndexChunk{ 0 };    // BulkIndex 行番号(=7)

		/** 植生頂点ストリーム(FoliageVertexData × vertexCount。0 = 植生でない)。Foliage.md M3。 */
		ZNPROPERTY(Field = 31) uint32_t foliageVertexCount{ 0 };
		ZNPROPERTY(Field = 32) uint32_t foliageChunk{ 0 };         // BulkIndex 行番号(=8)

		//--- コリジョン方針・物理 bulk(Collision.md §3-2)---
		/** 既定コリジョン方針(CollisionDefaultPolicy。配置側が AssetDefault のときの解決先)。 */
		ZNPROPERTY(Field = 33) uint32_t collisionDefault{ 0 };
		/** 凸包点列(CollisionHullPoint × count)。物理 bulk = 描画 bulk と独立に常駐/解放。 */
		ZNPROPERTY(Field = 34) uint32_t collisionHullPointCount{ 0 };
		ZNPROPERTY(Field = 35) uint32_t collisionHullPointChunk{ 0 }; // BulkIndex 行番号(=9)
		/** 物理 bulk + フラグ + 既定方針の内容ハッシュ(ComputeCollisionHash。形状キャッシュの世代キー)。 */
		ZNPROPERTY(Field = 36) uint64_t collisionHash{ 0 };
		/** kMeshProductFlag*(bit0 = 描画データ無し = Server profile の strip)。 */
		ZNPROPERTY(Field = 37) uint32_t productFlags{ 0 };
		/**
		* サブメッシュごとの UV 密度(subMeshes と同じ index。物体空間 1 単位あたりの uv0 の単位数。
		* ComputeSubMeshUvDensity)。テクスチャストリーミングの見積もりが「画面 1px に何テクセル載るか」を出すのに使う。
		* 0 = 不明(UV 退化等)。空 = この版より古い/算出しない書き出し(見積もりは近似へフォールバック)。
		*/
		ZNPROPERTY(Field = 38) ProductSpan<float> subMeshUvDensity{};

		//--- ページ化メッシュ(productFlags の kMeshProductFlagPaged。MeshStreaming.md §4.7)---
		// LOD0 の頂点/index/メッシュレット群(Field 1/2/12..21)は 0 で、描画はこれらを使う。bulk は全部 CAS。
		ZNPROPERTY(Field = 39) ProductSpan<MeshStreamingPage> streamingPages{};
		ZNPROPERTY(Field = 40) ProductSpan<uint32_t> streamingDependencies{};
		ZNPROPERTY(Field = 41) ProductSpan<StaticMeshSubMesh> streamingFallbackRanges{};
		ZNPROPERTY(Field = 42) MeshStreamingRootLayout streamingRoot{};
		ZNPROPERTY(Field = 43) uint32_t streamingClusterCount{ 0 };
		ZNPROPERTY(Field = 44) uint32_t streamingRootClusterCount{ 0 };
		ZNPROPERTY(Field = 45) uint32_t streamingFallbackVertexCount{ 0 };
		ZNPROPERTY(Field = 46) uint32_t streamingFallbackIndexCount{ 0 };
		ZNPROPERTY(Field = 47) Vector3f streamingPositionBias{};
		ZNPROPERTY(Field = 48) float streamingPositionStep{ 0.0f };
		ZNPROPERTY(Field = 49) uint32_t streamingRootChunk{ 0 };          // BulkIndex 行番号(=10)
		ZNPROPERTY(Field = 50) uint32_t streamingFallbackIndexChunk{ 0 }; // (=11)
		ZNPROPERTY(Field = 51) uint32_t streamingPageChunk{ 0 };          // (=12)
		ZNPROPERTY(Field = 52) uint32_t streamingLod0VertexCount{ 0 };    // 統計用(元メッシュ)
		ZNPROPERTY(Field = 53) uint32_t streamingLod0TriangleCount{ 0 };

		/** 追加の頂点属性(StaticMeshVertexAttributes × vertexAttributeCount。0 = 持たない)。VertexColorUv1.md §2.3。 */
		ZNPROPERTY(Field = 54) uint32_t vertexAttributeCount{ 0 };
		ZNPROPERTY(Field = 55) uint32_t vertexAttributeChunk{ 0 }; // BulkIndex 行番号(=13)
		ZNPROPERTY(Field = 56) uint32_t vertexAttributeFlags{ 0 }; // kMeshVertexAttribute*

		/** 階層カリングの木(uint × meshletHierarchyWordCount。0 = 木なし)。MeshletHierarchyCull.md §2.1。 */
		ZNPROPERTY(Field = 57) uint32_t meshletHierarchyWordCount{ 0 };
		ZNPROPERTY(Field = 58) uint32_t meshletHierarchyChunk{ 0 }; // BulkIndex 行番号(=14)
	};

	/**
	* サブメッシュごとの UV 密度(物体空間 1 単位あたりの uv0 の単位数)を求める。三角形ごとの
	* sqrt(UV 面積 / 物体空間の面積) を、面積で重み付けした **10 パーセンタイル(低密度側)**で代表させる。
	* 見積もりは密度で割る(画面上の UV 1 単位 = 1/密度 物体単位)ので、**密度が低い面ほど細かい mip が要る**。
	* 低密度側を採るのが細かさ優先の安全側(最小値にしないのは、UV が引き伸ばされた細い三角形 1 枚に全体が
	* 引っ張られないため)。結果は subMeshes と同じ長さ。面積を持つ三角形が無いサブメッシュは 0。
	*/
	[[nodiscard]] std::vector<float> ComputeSubMeshUvDensity(const RenderMeshData& mesh);

	/**
	* UV0 と UV1 の密度を 1 つにまとめる(UV1 を持つメッシュ)。両方が正 → 低い方(細かい mip を要求する側)、
	* 片方だけ正 → その値、両方 0(不明)→ 0。0 は「不明」なので正の値を上書きしない(VertexColorUv1.md §2.5)。
	*/
	[[nodiscard]] float CombineUvSetDensities(float uv0Density, float uv1Density) noexcept;

	/**
	* 描画トライメッシュを simple コリジョンとして使う(アセット明示 opt-in。建築・地形向け)。
	* 既定 OFF = 凸包未生成のメッシュはコリジョン無し(すり抜け。simple しかシミュレーションに使わない意味論)。
	*/
	inline constexpr uint32_t kCollisionFlagUseComplexAsSimple{ 1u << 0 };

	/**
	* cook の必須入口。BuildRenderMesh() / BuildSkinnedRenderMesh() の**前に必ず**呼ぶ。
	*  - topology / 属性チャンネル整合 / 非有限値の検証(MeshDescriptor::Validate。エラー = false)
	*  - 不足している faceVertex 法線の生成(欠落を固定値で置き換えない。FBX/glTF は法線なしソースが普通にある)
	*  - 接続情報の確定(以後 topology を変えない限り const 読みは並列安全)
	* outIssues(非 null)にはエラーと警告(縮退 polygon 等)を書き込む。false = cook 不可。
	*/
	[[nodiscard]] bool PrepareMeshDescriptorForCook(
		MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues = nullptr);

	/** BuildRenderMesh の選択肢。 */
	struct RenderMeshBuildOptions final
	{
		/**
		* 運ぶ追加の頂点属性(kMeshVertexAttribute*。VertexColorUv1.md)。0 = 運ばない(従来どおり)。
		* 要求しても、ソースに無い属性・全角が白の色は「持たない」になる。
		*/
		uint32_t vertexAttributes{ 0 };
	};

	/**
	* MeshDescriptor → 描画用メッシュへ変換する。
	* faceVertex を頂点とし(法線/UV の分割を保持)、polygon group を submesh にする。
	* 三角形化は MeshDescriptor::BuildTriangles()(earcut)= 正典三角形化を消費する。
	* index buffer と MikkTSpace 入力は同一の三角形列になる。
	* 事前に PrepareMeshDescriptorForCook() を呼ぶこと。outIssues(非 null)には
	* 非単純 polygon(fan フォールバック)の警告を**追記**する。
	*/
	[[nodiscard]] RenderMeshData BuildRenderMesh(
		const MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues = nullptr,
		const RenderMeshBuildOptions& options = {});

	/**
	* MikkTSpace 接線を**再計算**して <paramref name="mesh"/> の頂点へ焼き直す(cook 時の既定経路)。
	* タンジェントは派生データ(法線/UV から決定的に再構築可能)なので、真実は cook 側に置く —
	* アルゴリズム/フォーマット変更はツールスタンプ経由の再 cook だけで全メッシュへ自動反映され、
	* ソース(ZMGI)の再 import を要求しない。ZMGI 側の tangent はオーサリング済み値の持ち込み用
	* (cook 設定 useImportedTangents=true のときだけ採用)。
	* 実装: index 列をコーナー展開 → MikkTSpace(コーナー粒度=ベイカー同期の契約)→ 再溶接。
	* 三角形順と index 数は不変 = submesh 範囲は保存される。UV が全て (0,0) のメッシュは
	* 接線なし(w=0)へ揃える(シェーダは cotangent フォールバック)。
	* **static 専用**: スキンドはウェイトが vertices 並列のため溶接し直せない(呼ばないこと)。
	*/
	void RecomputeTangentsMikkTSpace(RenderMeshData& mesh);

	/**
	* メッシュレットと LOD チェーンを生成して <paramref name="mesh"/> に焼き込む(cook 時に呼ぶ)。
	* - サブメッシュ単位で meshlet 化する(meshlet はマテリアルスロットを跨がない)
	* - LOD は各段でサブメッシュ index を目標半減まで簡約(meshopt_simplify)し、段ごとに meshlet 化。
	*   簡約が進まなくなったら打ち切る(小さいメッシュは LOD0 のみ)
	* 既存の meshlet データは破棄して作り直す。頂点/インデックス/サブメッシュは変更しない。
	*/
	void BuildMeshlets(RenderMeshData& mesh);

	/**
	* メッシュレット/LOD DAG 生成のオプション(Foliage.md M0/M5)。
	* - aggregateGeometry: 葉・小枝のような**非連結の細片の集合**として簡約する。通常簡約の
	*   meshopt_SimplifyPrune(微小な非連結成分の削除)は葉を丸ごと消すので外し、細片は
	*   「近接する細片を統合して 1 枚へ置換(面積保存)」で粗くする。幹・枝のような連結面は通常簡約。
	*   既定 false = 従来(建築/プロップ向け)。
	* - sloppyFallback: 通常の簡約が目標に届かないグループを sloppy 簡約(位置だけ・頂点の格子併合)で目標まで落とす
	*   (MeshletCookQuality.md §3)。グループの外周(位置の辺)が変わる結果は捨てる(ひび割れを作らない)。集合体の経路には掛けない。
	*   テストが「簡約が止まったクラスタ」を作るために切る以外は既定のまま。
	*/
	/**
	* BuildMeshlets の診断の 1 段分(MeshletCookQuality.md §12。合否には使わない)。段 0 = LOD0 のクラスタ化(グループは無い = 発行の欄だけ)、
	* 段 L ≥ 1 = 段 L−1 のクラスタをグループ化して簡約し、段 L のクラスタを発行した結果。全サブメッシュの和(サブメッシュごとに別の DAG を積むが、
	* 表は段で足す)。三角形の欄(入力 … 最終)は「簡約を試みたグループ」(三角形 4 枚以上)の和(集合体の経路の扱いは下の注記)。
	* 恒等式(テスト `MeshletCookTest.DagLevelDiagnosticsMatchCookOutput` が確かめる): Σ clusters = クラスタ数、[0].clusters = LOD0 の数、
	* クラスタ数 − Σ clustersParented = 根の数、Σ groupsProgressed = dagGroups の数、inputClusters = clustersParented + clustersCarried + clustersUngroupable、
	* Σ lodSphereToChildHistogram = Σ lodSphereToExtentHistogram = groupsProgressed、箱の下端 × 件数 ≤ 比の和 ≤ 上端 × 件数。
	* lodSphereToChildHistogram[0](比 < 1)は親球が子球を包むので原理的には空だが、float の球計算の丸めで 1 ulp 下回る余地はある
	* (MeshletCookQuality.md §12.4。テストは決定的な合成の格子で 0 を見る。実アセットでも 0 件 = §12.4)。
	* 集合体(aggregateGeometry)の経路は目標 / 部品の削除 / sloppy を持たないので targetTriangles は足さず、simplified / pruned / final の
	* 3 欄に同じ最終の三角形数を入れる(入力 ≥ 簡約後 ≥ 削除後 ≥ 最終 の並びを保つため。集合体と通常の経路を同じ段で混ぜて読まない)。
	*/
	struct MeshletBuildLevelDiagnostics final
	{
		/** 三角形数 / 一意頂点数のヒストグラムの箱(16 刻み。最後の箱は上限 128 を含む)。 */
		static constexpr uint32_t kHistogramBins{ 8 };
		static constexpr uint32_t kHistogramBinWidth{ kMeshletMaxTriangles / kHistogramBins };
		/**
		* LOD 球の肥大の比(VeniceGpuGapPlan.md §4 P0(1))のヒストグラムの箱。箱 b = kLodSphereRatioLowerEdges[b] ≤ 比 < kLodSphereRatioLowerEdges[b+1]
		* (最後の箱は上限なし)。箱 0 = 比 < 1(「親球 ÷ 子球」は単調性から入らない。「÷ 広がり」は丸い形状で入る)、残りの 6 箱が 1.0〜1.25 / 1.25〜1.5 /
		* 1.5〜2 / 2〜3 / 3〜5 / 5+ の対数的な刻み。
		*/
		static constexpr uint32_t kLodSphereRatioBins{ 7 };
		static constexpr float kLodSphereRatioLowerEdges[kLodSphereRatioBins]{ 0.0f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 5.0f };
		/**
		* 比 → 箱の index。有限でない比(+∞ = 分母 0、NaN = 入力に NaN がある場合)は最後の箱(5+)= lodSphereTo*Degenerate と同じ集合。
		* constexpr にしない: constexpr + `x != x` の判定では MSVC(Debug)で NaN が箱 0 になった(定数評価の NaN 比較が偽になる、と推定。
		* テスト LodSphereRatioBinBoundaries が検出)。std::isnan は /fp:precise(既定)で正しい。
		*/
		[[nodiscard]] static uint32_t LodSphereRatioBin(const float ratio)
		{
			if (std::isnan(ratio))
			{
				return kLodSphereRatioBins - 1;
			}
			uint32_t bin{ 0 };
			for (uint32_t b = 1; b < kLodSphereRatioBins; ++b)
			{
				bin = ratio >= kLodSphereRatioLowerEdges[b] ? b : bin;
			}
			return bin;
		}
		/**
		* 発行したクラスタ(葉)の停止理由の境目: 三角形 ≥ kTriangleBoundMinTriangles = 三角形律速、そうでなく一意頂点 ≥ kVertexBoundMinVertices =
		* 頂点律速(あと 1 枚足すと最大 3 頂点増えて 128 を超えうる)、どちらでもない = 端数(入力が尽きた / 隣接が無く育てられなかった)。
		*/
		static constexpr uint32_t kTriangleBoundMinTriangles{ kMeshletMaxTriangles * 7 / 8 };
		static constexpr uint32_t kVertexBoundMinVertices{ kMeshletMaxVertices - 3 };

		//--- グループ化(段 ≥ 1)---
		uint64_t inputClusters{ 0 };          // この段に入ったクラスタ(前の段の発行 + 持ち越し)
		uint64_t clustersUngroupable{ 0 };    // 分割で全部が単独になり、この段で根に確定したクラスタ(グループは数えない)
		uint64_t groups{ 0 };                 // グループ数(分割の結果)
		uint64_t groupsProgressed{ 0 };       // 親を作れたグループ(= dagGroups に記録される)
		uint64_t groupsCarriedTooSmall{ 0 };  // 三角形 4 枚未満で持ち越したグループ
		uint64_t groupsCarriedNoProgress{ 0 }; // 簡約が進まず持ち越したグループ
		uint64_t groupsCarriedEmptyEmit{ 0 }; // 簡約が退化してクラスタを生めず持ち越したグループ
		uint64_t clustersParented{ 0 };       // 親が付いたクラスタ(groupsProgressed の members)
		uint64_t clustersCarried{ 0 };        // 次の段へ持ち越したクラスタ
		//--- 三角形(簡約を試みたグループの和)---
		uint64_t inputTriangles{ 0 };
		uint64_t targetTriangles{ 0 };        // 目標(入力 × 1/2)
		uint64_t simplifiedTriangles{ 0 };    // 通常簡約の直後
		uint64_t prunedTriangles{ 0 };        // 自由な部品の削除の後
		uint64_t finalTriangles{ 0 };         // sloppy 退避の後(= 簡約の最終。持ち越したグループの分も含む)
		uint64_t carriedTriangles{ 0 };       // 持ち越したグループの入力三角形(理由を問わず)
		uint64_t groupsPruned{ 0 };           // 部品を消したグループ
		uint64_t groupsSloppyAdopted{ 0 };    // sloppy の結果を採用したグループ
		//--- 頂点を動かす簡約(MeshletBuildOptions::vertexUpdateFromLevel。MeshletCookQuality.md §16)---
		uint64_t groupsVertexUpdated{ 0 };    // meshopt_simplifyWithUpdate で簡約したグループ
		uint64_t vertexUpdateAppendedVertices{ 0 }; // そのグループで mesh.vertices の末尾へ足した頂点(後で使われずに詰めた分も含む)
		uint64_t vertexUpdateOpenBorderMoved{ 0 }; // そのうち元の頂点がメッシュの開いた縁にあり、位置が動いた頂点(縁は固定しない = 2026-10-13 ユーザー決定。参考の診断)
		double vertexUpdateOpenBorderMaxMove{ 0.0 }; // その移動量の最大(m。足し込みは最大)
		// ウェッジごとの簡約(simplifier = Hoppe。§19)の返した形の誤差 / 属性の誤差の最大(m。足し込みは最大)。groupsVertexUpdated・
		// vertexUpdateAppendedVertices・vertexUpdateOpenBorderMoved(= 動いた開いた縁・不連続線の上の位置)もこの簡約で数える。
		double hoppeShapeErrorMax{ 0.0 };
		double hoppeAttributeErrorMax{ 0.0 };
		uint64_t hoppeStalledEdges[4]{ 0, 0, 0, 0 };
		uint64_t hoppeNonManifoldLocked{ 0 };
		// 属性の重みの尺度に使った値の和(§21。グループごとに足す。平均 = 和 ÷ groupsVertexUpdated)。入力から決めた尺度(今の既定)と、実際に使った尺度。
		double hoppeInputMeanEdgeSum{ 0.0 };
		double hoppeInputUvDensitySum{ 0.0 };
		double hoppeUsedMeanEdgeSum{ 0.0 };
		double hoppeUsedUvDensitySum{ 0.0 };
		uint64_t hoppeCarryGroups{ 0 }; // MeshletBuildOptions::hoppeCarrySmallPartsMeanTriangles で持ち越しにしたグループ(§23)
		// この段に入ったクラスタ(前の段の発行 + 持ち越し)が覆う LOD0 の範囲(LOD0 を追うとき = lodErrorSource Lod0Sampled / 属性の取り直し。§24)。
		// 範囲の三角形の和 / そのうち同じ三角形が 2 回以上入った分(重複)/ この段に入ったサブメッシュの LOD0 の三角形の和。正しく分けていれば
		// lod0RangeTriangles = lod0RangeExpectedTriangles・重複 0。
		uint64_t lod0RangeTriangles{ 0 };
		uint64_t lod0RangeDuplicateTriangles{ 0 };
		uint64_t lod0RangeExpectedTriangles{ 0 };
		uint64_t hoppeRelaxedGroups{ 0 }; // 位相の規則を外して続けたグループ // 3 枚以上が使う辺の端点として固定した位置(HoppeSimplifyResult::nonManifoldLockedPositions の和) // 目標に届かなかったグループの残った辺の縮約できない理由(HoppeSimplifyResult::stalledEdges の和)
		//--- 属性の取り直し(MeshletBuildOptions::attributeResolve。MeshletCookQuality.md §18)---
		uint64_t attributeResolveCorners{ 0 };          // 見た角(Lock されていない頂点の角)
		uint64_t attributeResolveUnmatchedCorners{ 0 }; // 同じ向きの元の面が見つからず元の値のままにした角
		uint64_t attributeResolveAppendedVertices{ 0 }; // mesh.vertices の末尾へ足した頂点(後で使われずに詰めた分も含む)
		uint64_t attributeResolveSplitVertices{ 0 };    // 角を 2 つ以上の頂点に分けた(硬いエッジを作った)頂点
		//--- 一意位置(この段のクラスタが参照する位置の代表)。Lock の内訳は 1 位置 1 欄(サブメッシュ境界 > グループ境界)。継ぎ目は固定ではないので
		//    Lock の内訳とは独立に数える(MeshletBoundaryPricing.md D13-1)---
		uint64_t uniquePositions{ 0 };
		uint64_t lockedSubmeshBorder{ 0 };    // サブメッシュ境界(全段で Lock。テスト専用の固定 pinnedVertexLock もここに入る)
		uint64_t lockedGroupBorder{ 0 };      // この段のグループ境界(Lock)
		uint64_t seamPositions{ 0 };          // 継ぎ目 = 複製間で UV0 / 色 / UV1 が違う位置(固定ではない。Lock の内訳と重なりうる)
		//--- 段の誤差 stepError を決めた項(親を作れたグループ。§1 の式 max(min(max(簡約, sloppy × 2), 辺の上限), 部品, 不連続線のずれ))---
		uint64_t stepErrorFromSimplify{ 0 };  // 通常簡約の返り値がそのまま
		uint64_t stepErrorFromSloppy{ 0 };    // sloppy の誤差(× 2)が簡約の返り値を上回った
		uint64_t stepErrorEdgeCapped{ 0 };    // 辺の長さの上限で頭打ち
		uint64_t stepErrorFromPrune{ 0 };     // 消した部品の半径が下限として勝った
		uint64_t stepErrorFromDiscontinuity{ 0 }; // 不連続線のずれ(D2')が下限として勝った
		uint64_t stepErrorOther{ 0 };         // 集合体の経路 / 位置の標本距離(実験の定数)
		double stepErrorSum{ 0.0 };           // 平均 = stepErrorSum / groupsProgressed
		float stepErrorMax{ 0.0f };
		float groupErrorMax{ 0.0f };          // 累積(子の最大 + stepError)の最大
		//--- LOD 球の肥大(親を作れたグループ。グループ球 = 子の LOD 球を包む球 = 発行するクラスタの LOD 球。VeniceGpuGapPlan.md §4 P0(1))---
		uint64_t lodSphereToChildHistogram[kLodSphereRatioBins]{};  // グループ球の半径 ÷ メンバー(子)の LOD 球の最大半径
		uint64_t lodSphereToExtentHistogram[kLodSphereRatioBins]{}; // グループ球の半径 ÷ (グループの入力三角形の AABB の対角 ÷ 2)
		double lodSphereToChildSum{ 0.0 };    // 有限の比の和(平均 = ÷ (groupsProgressed − *Degenerate))。有限でない比は箱(5+)と下の件数に入れる
		double lodSphereToExtentSum{ 0.0 };
		uint64_t lodSphereToChildDegenerate{ 0 };  // 比が有限でないグループ(+∞ = 子球の最大半径が 0 でグループ球の半径 > 0、NaN = 入力に NaN)。箱 5+ に含まれる
		uint64_t lodSphereToExtentDegenerate{ 0 }; // 同(+∞ = AABB の対角が 0)
		//--- 発行したクラスタ(段 0 = LOD0)---
		uint64_t clusters{ 0 };
		uint64_t emittedTriangles{ 0 };
		uint64_t emittedVertices{ 0 };        // 一意頂点数の和(平均 = emittedVertices / clusters)
		uint64_t triangleHistogram[kHistogramBins]{};
		uint64_t vertexHistogram[kHistogramBins]{};
		uint64_t clustersTriangleBound{ 0 };  // 三角形律速
		uint64_t clustersVertexBound{ 0 };    // 頂点律速
		uint64_t clustersPartial{ 0 };        // 端数
		//--- クラスタ化の呼び出しごと(BuildAndEmit 1 回 = 段 0 は 1 サブメッシュの LOD0、段 ≥ 1 は 1 グループの簡約結果。MeshletCookQuality.md §14)。
		//    箱 = 入力の三角形数(kEmitCallSizeLowerEdges の下端を含む)。下限 = max(ceil(三角形 / 128), ceil(一意頂点 / 128))(頂点は index で数える
		//    = 継ぎ目の複製は別の頂点)。クラスタ − 下限 = その分割器が下限より多く作った数。入力が 1 クラスタに収まる呼び出しの端数は避けられない ---
		static constexpr uint32_t kEmitCallSizeBins{ 6 };
		static constexpr uint32_t kEmitCallSizeLowerEdges[kEmitCallSizeBins]{ 0, 128, 256, 512, 1024, 4096 };
		[[nodiscard]] static uint32_t EmitCallSizeBin(const uint64_t triangles)
		{
			uint32_t bin{ 0 };
			for (uint32_t b = 1; b < kEmitCallSizeBins; ++b)
			{
				bin = triangles >= kEmitCallSizeLowerEdges[b] ? b : bin;
			}
			return bin;
		}
		uint64_t emitCallsBySize[kEmitCallSizeBins]{};
		uint64_t clustersBySize[kEmitCallSizeBins]{};
		uint64_t clustersLowerBoundBySize[kEmitCallSizeBins]{};
		uint64_t clustersPartialBySize[kEmitCallSizeBins]{};
		//--- 未充填の三角形スロット = Σ (128 − クラスタの三角形数) の出どころ(§14)。クラスタごとに順に振る: 入力(段 0 = サブメッシュ、
		//    段 ≥ 1 = グループの簡約結果)が 128 枚未満 → 一意頂点 ≥ 125 で止まった → 位置でつないだ部品が全部 128 枚未満のクラスタ →
		//    残りは呼び出しごとに「入力の三角形数が 128 の倍数でない分 = 128 × ceil(n / 128) − n」まで rounding、超えた分を cut(分割器の切り方)。
		//    unfilledSlots = smallInput + vertexBound + smallParts + rounding + cut。smallInputSameMaterial は smallInput のうち同じ materialSlot の
		//    別サブメッシュがある分(入力を統合できる分)---
		uint64_t unfilledSlots{ 0 };
		uint64_t unfilledSmallInput{ 0 };
		uint64_t unfilledSmallInputSameMaterial{ 0 };
		uint64_t unfilledVertexBound{ 0 };
		uint64_t unfilledSmallParts{ 0 };
		uint64_t unfilledRounding{ 0 };
		uint64_t unfilledCut{ 0 };
		double clusterRadiusSum{ 0.0 }; // 発行したクラスタのカリング球(StaticMeshMeshlet::radius)の半径の和
	};

	/** BuildMeshlets の診断(合否には使わない。MeshletBuildOptions::diagnostics に渡すと足し込まれる。既定の nullptr では一切数えない)。 */
	struct MeshletBuildDiagnostics final
	{
		/** 前の段のグループ境界だった頂点(位置の代表)のうち、この段のクラスタが参照したもの / そのうちこの段のグループの内側に入ったもの(全段の和)。 */
		uint64_t previousBorderVertices{ 0 };
		uint64_t releasedBorderVertices{ 0 };
		uint32_t dagLevels{ 0 }; // 積んだ段の数の最大(サブメッシュ間)
		/** 頂点を動かす簡約(vertexUpdateFromLevel)で最終的に残った追加の頂点(使われない分を詰めた後。= 頂点の増分)。 */
		uint64_t vertexUpdateKeptVertices{ 0 };
		/**
		* 属性の取り直し(attributeResolve)を使ったときの、最終的に残った追加の頂点(使われない分を詰めた後)。頂点を動かす簡約と併用したときは、
		* この欄も vertexUpdateKeptVertices も「両方で足した頂点の合計」になる(区別しない)。
		*/
		uint64_t attributeResolveKeptVertices{ 0 };
		/** 属性の取り直しの溶接の角度(度)の和と、それを決めたメッシュの数(平均 = 和 ÷ 数)。元のメッシュの硬いエッジから決めた値(§18)。 */
		double attributeResolveWeldDegreesSum{ 0.0 };
		uint64_t attributeResolveMeshes{ 0 };
		/** 段ごとの表(index = 段。[0] = LOD0、[L] = 段 L。足し込んだ段まで伸びる。MeshletCookQuality.md §12)。 */
		std::vector<MeshletBuildLevelDiagnostics> levels{};
		/** 段 level の行(無ければそこまで伸ばす)。 */
		[[nodiscard]] MeshletBuildLevelDiagnostics& Level(const uint32_t level)
		{
			if (levels.size() <= level)
			{
				levels.resize(static_cast<size_t>(level) + 1);
			}
			return levels[level];
		}
	};
	/**
	* 診断を足し込む(複数メッシュの合計。段の表は段ごとに足し、最大値の欄は最大を取る、dagLevels は最大)。
	* 欄を足したらここにも足す(テスト `MeshletCookTest.AccumulateMeshletBuildDiagnosticsCoversEveryField` が全バイトで漏れを見る)。
	*/
	void AccumulateMeshletBuildDiagnostics(MeshletBuildDiagnostics& into, const MeshletBuildDiagnostics& from);

	/**
	* クラスタ分割の方式(MeshletCookQuality.md §10)。Default = BuildMeshlets.cpp の定数(kClusterSpatial)に従う = cook の既定。
	* 診断の A/B(§12 の `MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*`)がこれで従来 / 空間分割を並べる。cook 形式は変わらない。
	*/
	enum class MeshletClusterPartitioning : uint8_t
	{
		Default,
		Greedy,  // meshopt_buildMeshlets(球とコーン。今の既定)
		Spatial, // meshopt_buildMeshletsSpatial(軸平行の再帰二分割。最小三角形・fill は MeshletBuildOptions::spatial*、既定は BuildMeshlets.cpp の定数)
		FillAware, // Zen の空間分割(FillAwareClusterizer。分割候補の費用 = SAH + 増えるクラスタ数 + 切った頂点。MeshletCookQuality.md §14.3)
	};

	/**
	* 不連続線(継ぎ目)のずれを段の誤差の下限に入れる方式(MeshletBoundaryPricing.md D2'、MeshletCookQuality.md §13.3 の実験 3)。
	* 段の誤差の形が変わるだけで、簡約の結果(クラスタ・三角形)は変わらない。
	*/
	enum class MeshletDiscontinuityBound : uint8_t
	{
		Full,       // 不連続線のずれをそのまま下限にする(段階 1 の既定)
		EdgeCapped, // 下限を辺の長さの上限(簡約の誤差と同じ ErrorEdgeLimit)で頭打ちにする = min(ずれ, 辺の上限)
		Off,        // 下限に入れない(不連続線を測らない)
	};

	/**
	* 段の誤差(LOD 選択に使う値)の出どころ(MeshletCookQuality.md §17.4)。簡約の結果(クラスタ・三角形)は変わらず、誤差の値だけが変わる。
	*/
	enum class MeshletLodErrorSource : uint8_t
	{
		Simplify,     // 簡約の返り値(位置 + 属性の二次誤差)。辺の上限で頭打ち(既定 = 従来)
		SampledShape, // 入力と出力の両方向の位置の標本距離の最大(属性を含まない。辺の上限なし。§7 の E2 と同じ)
		ShapeCapped,  // 簡約の返り値を「標本距離 × lodErrorShapeCapFactor」と辺の上限で頭打ち(属性の項が形のずれを大きく超える段だけ下がる)
		HoppeShape,   // simplifier = Hoppe の形の誤差だけ(属性の項を入れない。辺の上限・部品の下限・sloppy は Simplify と同じ。§20 の比較用。Meshopt では Simplify と同じ)
		// 段の出力と、そのグループが覆う LOD0 の面(生成したクラスタごとに分け直した範囲 = 段ごとに LOD0 の分割)との両方向の標本誤差
		// (MeshletCookQuality.md §24。§7 の E4 の範囲を直したもの)。分位 = lodErrorLod0Quantile(1 = 最大)、法線の項 = lodErrorLod0NormalScale
		// (0 = 形だけ)。段の増分を積まない(グループの誤差 = max(子の最大, これ))。辺の上限・部品の下限・sloppy の ×2 は掛けない。集合体では使わない。
		Lod0Sampled,
	};

	/**
	* 簡約の後に、三角形の角(ウェッジ)ごとに法線と接線を元の面から取り直す方式(MeshletCookQuality.md §18)。
	* 元の面 = そのグループが覆う LOD0 の三角形。候補は出力の三角形と同じ向き(面法線の内積 > 0.5 = 60° 以内)の面だけ(薄い板の裏や大きく傾いた側面を拾わない)。
	* 同じ頂点の角どうしは、法線が溶接の角度以内なら 1 頂点にまとめ、超えたら別の頂点に分ける(= 必要な所に硬いエッジを作る)。
	* Lock された頂点(グループ境界・サブメッシュ境界)は元のまま。UV・色・UV1 は取り直さない(継ぎ目を壊さない)。位置は変えない。
	*/
	enum class MeshletAttributeResolve : uint8_t
	{
		Off,   // 取り直さない(既定)
		Point, // 角から重心側へ少し寄せた 1 点の最近点で補間した値
		Fit,   // 角が代表する出力三角形の 1/3 の範囲(9 点の標本のうち、その角の重みが最大の点)の最近点で補間した値の面積重み付き平均
	};

	/** グループの簡約に使う簡約器(MeshletBuildOptions::simplifier。MeshletCookQuality.md §19)。 */
	enum class MeshletSimplifier : uint8_t
	{
		Meshopt, // meshoptimizer(既定。quadricSimplify / vertexUpdateFromLevel の切り替えもこの中)
		Hoppe,   // ウェッジごとの属性二次形式の簡約(HoppeSimplify.h。設定 = MeshletBuildOptions::hoppe)
	};

	/**
	* ウェッジの二次形式の更新方式(MeshletCookQuality.md §21 の診断。既定 Rebuild = 従来)。
	* Carry / Memoryless は属性の重みを固定して使う(Carry は二次形式に重みが入ったまま段をまたぐので必須。BuildMeshlets は LOD0 全体から決める)。
	*/
	enum class HoppeQuadricUpdate : uint8_t
	{
		Rebuild,    // 1 回の呼び出しの中では縮約で足し続け、次の段(呼び出し)では簡約済みの面から作り直す(従来)
		Carry,      // 元の面(LOD0)の二次形式を、頂点と一緒に段をまたいで持ち越す(HoppeQuadricStore。グループ境界の頂点も各グループの差分を足す)
		Memoryless, // 縮約ごとに、残る頂点とその隣の二次形式を今の面から作り直す(Hoppe 1999 §6.1。段の始めも今の面から)
	};

	/** 属性の重みの尺度の基準(HoppeSimplifySettings::reference。valid = false なら呼び出しの入力から決める = 従来)。 */
	struct HoppeWeightReference final
	{
		bool valid{ false };
		double meanEdge{ 0.0 };   // 平均辺長
		double uvDensity{ 0.0 };  // 辺の 3D の長さの和 ÷ UV0 の長さの和
		double uv1Density{ 0.0 }; // UV1 の同じ値
	};

	/** 属性の重みの決め方(§19 の「重みの尺度」)。どれも「属性の差 1 単位 = 何の長さの形の誤差と同じ重さか」を局所の長さで決める。 */
	struct HoppeSimplifySettings final
	{
		// 法線の差(単位ベクトルの差 ≒ ラジアン)1 = 入力の平均辺長 × normalScale の距離。
		float normalScale{ 0.5f };
		// UV0 の差を 3D の距離へ換算する(入力の辺の 3D の長さの和 ÷ UV の長さの和 = 局所の UV 密度)× uvScale。テクスチャが面に沿って
		// その距離だけ滑るのと同じ重さ。
		float uvScale{ 1.0f };
		// 色の差 1(0..1)= 平均辺長 × colorScale。
		float colorScale{ 0.5f };
		// UV1 は UV0 と同じ決め方(UV1 の密度)× uv1Scale。
		float uv1Scale{ 1.0f };
		// 開いた縁の拘束の重み(三角形の面積 × これ。1 = 縁の線が面内でずれる距離を、面からのずれと同じ重さにする)。
		float boundaryWeight{ 16.0f };
		// 不連続線(UV の継ぎ目・硬いエッジ・色 / UV1 の境界)の拘束の重み(同じ定義)。
		float seamWeight{ 1.0f };
		// 法線を位置 p で解き直す。false = 組のウェッジのうち p に最も近いものの法線をそのまま使う(UV などの他の属性は解く)。
		bool solveNormals{ true };
		// 段階 ②: 端点に加えて最適な位置(と中点)を候補にする。false = 段階 ①(端点の候補だけ。採点と残す属性はウェッジごとの最適化)。
		// 最適な位置は、両端が動けて、開いた縁・不連続線の上の端点はその線に沿った辺(線の分岐でない)のときだけ候補にし、近傍の外・
		// 線分 ab から |ab| の半分より離れる・三角形が裏返る / 法線が 60° より回るなら採らない(端点・中点へ戻す)。
		bool optimalPlacement{ true };
		// 体積を保つ拘束(Hoppe 1999 §6.2)。最適な位置にだけ効く。
		bool preserveVolume{ true };
		// 縮約の優先度を二次形式の値 ÷ 面積の和(= 距離の 2 乗の次元)にする。false = 面積で重み付けした生の値(Garland–Heckbert / Hoppe の
		// 優先度。小さな三角形が先に潰れ、大きさの揃わない資産では小さな部品の大きなずれが先に選ばれる)。
		bool normalizedPriority{ false };
		// 入力で同じ位置・同じ法線だったウェッジ(UV の継ぎ目などで分かれただけ)の法線を、縮約後も 1 つの値として解く(面積で重み付けた
		// 平均 = 位置を固定したときの共有の最適解。位置の解には入れない近似)。false = ウェッジごとに独立に解く(継ぎ目で法線が割れうる)。
		bool shareNormals{ false };
		// 消える三角形の第 3 頂点が三角形を失う縮約(小さな部品・耳の三角形が消える)を、半径を誤差の下限にして許す。false = しない
		// (部品は呼び出し側の削除に任せる)。
		bool allowPartRemoval{ true };
		// 縮約で残る三角形の法線がこれより回る(度)位置は採らない(薄い二層を頂点が突き抜けて面が立つのを止める)。裏返り(90° を超えて回る)は
		// この値によらず拒む(180 = 裏返りだけを拒む)。
		float maxNormalDeviationDegrees{ 60.0f };
		// リンク条件(a と b の共通の隣が消える三角形の第 3 頂点だけ)を守る。false = 守らない(辺多様体でない結果を許す。meshoptimizer と同じ)。
		bool linkCondition{ true };
		// 3 枚以上の三角形が使う辺(辺多様体でない)の端点を動かさない。
		bool lockNonManifold{ true };
		// 上の 2 つの規則で目標に届かないとき、規則を外して続ける(四面体まで簡約された小さな箱・壁に刺さった板などで止まらない)。
		bool relaxTopologyWhenStalled{ true };
		// 段階 ③: 出力で硬いエッジを作るしきい値(度)。0 = 作らない。
		float hardEdgeDegrees{ 0.0f };
		// §21 の診断(opt-in): 属性の重みの尺度(平均辺長・UV 密度)。valid なら呼び出しの入力ではなくこの値で決める。
		HoppeWeightReference reference{};
		// §21 の診断(opt-in): BuildMeshlets が reference を LOD0 全体から 1 回決めて、全段・全グループで同じ重みを使う。
		bool weightsFromSource{ false };
		// §21 の診断(opt-in): 二次形式の更新方式。Carry は BuildMeshlets が LOD0 全体から重みを決める(weightsFromSource と同じ)。
		HoppeQuadricUpdate quadricUpdate{ HoppeQuadricUpdate::Rebuild };
	};

	/**
	* メッシュレット / LOD DAG の生成の設定。**構造体の既定 = cook の既定**(既定値の出どころはここ 1 か所。2026-10-13 の V3 =
	* MeshletBoundaryPricing.md §9.7: 不連続線のずれを段の誤差の下限に入れない・属性の重みに辺長の係数を掛けない・重み 法線 0.5 / UV0 0.25 /
	* 色 0.5 / UV1 0.25・ErrorClamped なし)。cook ホスト(MeshCookHostApi.cpp の kCookMeshletOptions)は既定をそのまま使い、実験の上書きが
	* 要るときだけそこに書く。cook ホストを通らない生成(エディタのプレビュー・植生のランタイム生成・テスト)も同じ既定になる。
	* 既定を変えると cook ツールのソース閉包スタンプが変わり、次の cook で全メッシュが cook し直しになる(RenderMesh.h なので全モジュールの再ビルドも)。
	*/
	struct MeshletBuildOptions final
	{
		bool aggregateGeometry{ false };
		bool sloppyFallback{ true };
		/**
		* グループ化の重み(MeshletCookQuality.md §11): 前の段のグループ境界だった頂点を共有する隣接の重み = 1 + これ(通常の共有頂点は 1)。
		* 0 = 従来(meshopt_partitionClusters と同じ重み)。groupMinSharedVertices 未満しか共有しない隣接(角で触れるだけ)は相手にしない(0 = 切らない)。
		* 既定は両方 0(従来): Venice では境界の解放が 62% → 73% に増えても根・三角形・差分画素は変わらないか少し悪い(§11.3)。実験用の opt-in。
		*/
		uint32_t groupLockedBorderWeight{ 0 };
		uint32_t groupMinSharedVertices{ 0 };
		/** 診断の出力先(null 可)。 */
		MeshletBuildDiagnostics* diagnostics{ nullptr };
		/**
		* 通常簡約を属性込み QEM + 最適配置(QuadricSimplify)で行う(MeshletCookQuality.md §8)。既定 false = meshoptimizer(既存の頂点へ潰すだけ)。
		* Venice c01 では同じ三角形数で画質が meshoptimizer に届かなかった(§8 の表)ので実験用の opt-in。
		*/
		bool quadricSimplify{ false };
		/**
		* グループの簡約(通常簡約)だけを切り替える(MeshletCookQuality.md §19)。Hoppe = ウェッジごとの属性二次形式の簡約(SimplifyHoppe。設定は hoppe)。
		* グループ化・部品の削除・sloppy の退避・クラスタ化・DAG の積み方は同じ。段の誤差は簡約の返す誤差(位置 + 属性の合計)を、今までの式
		* (辺の長さの上限など)に入れる。集合体(aggregateGeometry)の経路・SkinnedMesh(BuildSkinnedMeshlets が Meshopt にする)では使わない。
		* Hoppe では quadricSimplify・vertexUpdateFromLevel・attributeResolve は使わない。既定 Meshopt。
		*/
		MeshletSimplifier simplifier{ MeshletSimplifier::Meshopt };
		HoppeSimplifySettings hoppe{};
		/**
		* 属性の重みをグループの平均辺長に対する比率として掛ける(尺度不変。MeshletCookQuality.md §9 の 2)。false = 絶対単位(m)の重み。
		* 既定 false(2026-10-13 から。meshoptimizer 1.3 の属性誤差は既に局所の辺長に比例するので、係数を掛けると辺長の 2 乗になる =
		* MeshletCookQuality.md §13.5)。true は段階 1 の挙動を再現する実験・テスト用。
		*/
		bool scaleInvariantWeights{ false };
		/**
		* 簡約が見る属性の重み(meshopt_simplifyWithAttributes の attribute_weights。MeshletCookQuality.md §13.1 A1)。法線は 3 成分、UV0 は 2 成分、
		* 頂点カラーは 4 成分、UV1 は 2 成分に同じ値を使う(色 / UV1 は追加の頂点属性を持つメッシュだけ)。scaleInvariantWeights が true なら
		* さらにグループの平均辺長の係数を掛ける。0 の属性は誤差に入らない。既定は段階 1 と同じ値(法線 0.5・UV0 0.25・色 0.5・UV1 0.25)。
		*/
		float normalAttributeWeight{ 0.5f };
		float uv0AttributeWeight{ 0.25f };
		float colorAttributeWeight{ 0.5f };
		float uv1AttributeWeight{ 0.25f };
		/** 不連続線のずれの下限(MeshletDiscontinuityBound)。既定 Off(2026-10-13 から。Full = 段階 1 の挙動は実験・テスト用の opt-in)。 */
		MeshletDiscontinuityBound discontinuityBound{ MeshletDiscontinuityBound::Off };
		/**
		* 簡約に meshopt_SimplifyErrorClamped を付ける(MeshletCookQuality.md §7 E5 / §13.1 A2。meshoptimizer 1.3 以降)。既定 false。
		* 1.3 より古いヘッダでは付けられないので、true なら BuildMeshlets が stderr に警告を出して付けずに進む。
		*/
		bool simplifyErrorClamped{ false };
		/**
		* グループの簡約(meshopt_simplifyWithAttributes。通常の経路と集合体の連結面)に meshopt_SimplifySparse を付ける(MeshletCookQuality.md §25 の
		* 尺度不変の診断 opt-in)。false(既定)= 全頂点を渡す(meshoptimizer は渡した全頂点の範囲で位置を正規化する)。true = グループが参照する頂点だけ。
		*/
		bool simplifySparse{ false };
		/** 段の誤差の出どころ(MeshletLodErrorSource)。既定 Simplify = 従来。実験用の opt-in(§17.4)。 */
		MeshletLodErrorSource lodErrorSource{ MeshletLodErrorSource::Simplify };
		/** ShapeCapped の係数 k(段の誤差 ≤ k × 標本距離)。 */
		float lodErrorShapeCapFactor{ 2.0f };
		/**
		* Lod0Sampled の分位(標本点ごとの誤差の分布のどこを段の誤差にするか。1 = 最大、0.99 = P99)。両方向それぞれの分位の大きい方。
		* 標本 = 三角形ごとに 3 頂点・3 辺の中点・重心(LOD0 側は出力の三角形数の 8 倍(下限 4096 枚)まで等間隔に間引く)。
		*/
		float lodErrorLod0Quantile{ 1.0f };
		/**
		* Lod0Sampled の法線の項の係数 k(0 = 形だけ)。標本点の誤差 = min over 相手の三角形 (距離 + k × 出力の三角形の平均辺長 × tan(法線の角度差))。
		* 法線 = 頂点の法線を重心座標で補間した値(出力は描く法線、LOD0 は元の法線)。角度は 75° で頭打ち。
		*/
		float lodErrorLod0NormalScale{ 0.0f };
		/**
		* グループ誤差の積み方(MeshletCookQuality.md §20 の比較用 opt-in)。false = 子の最大 + 段の誤差(既定 = 従来)、true = max(子の最大, 段の誤差)。
		* どちらも親 ≥ 子(単調)。
		*/
		bool groupErrorMax{ false };
		/** 1 グループの目標クラスタ数(0 = 既定の 8。上限は目標 + 目標 / 3)。§20 のグループ境界の切り分け用の opt-in。 */
		uint32_t groupTargetClusters{ 0 };
		/**
		* simplifier = Hoppe で hoppe.quadricUpdate が Carry 以外のとき、連結成分(位置でつながった塊)の三角形数の平均がこれ以下のグループだけ
		* 元の面の二次形式を持ち越す(Carry。重みは LOD0 全体から決めた値)。他のグループは hoppe の設定のまま。0 = 使わない(既定)。
		* 小さな部品の多い資産(植木鉢)で段ごとの作り直しが損になる分を切り替える比較用の opt-in(MeshletCookQuality.md §21.4・§23)。
		* 持ち越しの入れ物は他のグループが簡約した頂点を知らない(その頂点は LOD0 の値か今の面から作る = 近似)。
		*/
		float hoppeCarrySmallPartsMeanTriangles{ 0.0f };
		/**
		* 元の三角形のうち LOD0 に残す割合(0 < x < 1 なら、サブメッシュごとに通常の簡約でこの割合まで落としてから LOD0 にする。1 = 全部)。
		* UE の Nanite 設定 Keep Triangle Percent に相当する比較用の診断 opt-in(MeshletCookQuality.md §17.5)。集合体では使わない。
		*/
		float lod0KeepRatio{ 1.0f };
		/**
		* 頂点の位置と属性を動かす簡約(meshopt_simplifyWithUpdate。MeshletCookQuality.md §16)を使う最初の段。0 = 使わない(全段
		* meshopt_simplifyWithAttributes = 既存の頂点へ潰すだけ)、L ≥ 1 = 段 L 以降(段 L = 段 L−1 のクラスタをまとめて簡約して段 L のクラスタを作る段)。
		* グループの頂点の局所配列(位置 + 属性)で簡約し、位置か属性が変わった頂点は mesh.vertices(と vertexAttributes)の末尾へ足す
		* (元の頂点は細かい段のクラスタが参照しているので書き換えない)。固定(グループ境界・サブメッシュ境界・pinnedVertexLock)は引き継ぐ =
		* 境界の頂点は動かない(ひび割れなし)。集合体(aggregateGeometry)と QEM(quadricSimplify)の経路では使わない。
		* SkinnedMesh は使わない(ウェイトの並列配列が合わなくなる。BuildSkinnedMeshlets が 0 にする)。
		*/
		uint32_t vertexUpdateFromLevel{ 0 };
		/** 頂点を動かす段で使う法線の重み(normalAttributeWeight の代わり。UV0 / 色 / UV1 の重みは同じ)。 */
		float vertexUpdateNormalWeight{ 0.25f };
		/**
		* 簡約の後に角(ウェッジ)ごとに法線・接線を元の面から取り直す(MeshletAttributeResolve。MeshletCookQuality.md §18)。既定 Off。
		* 段 1 以降の全段で、簡約(simplifyWithAttributes でも simplifyWithUpdate でも)・部品の削除・sloppy の後、クラスタ化の前に掛ける。
		* 取り直した値が元の頂点と違う角は mesh.vertices(と vertexAttributes)の末尾へ足した頂点を参照する(元の頂点は細かい段が参照するので
		* 書き換えない)。集合体(aggregateGeometry)・QEM(quadricSimplify)の経路では使わない。SkinnedMesh は使わない(BuildSkinnedMeshlets が Off にする)。
		* 段の誤差(LOD 選択)は変えない。
		*/
		MeshletAttributeResolve attributeResolve{ MeshletAttributeResolve::Off };
		/** 溶接の角度(度)。0 = メッシュごとに元の硬いエッジ(同じ位置の頂点の法線の割れ)の角度の分布から決める(§18)。 */
		float attributeResolveWeldDegrees{ 0.0f };
		/**
		* 取り直した法線を次の段の簡約の入力にするか(§18)。true(既定)= 取り直した頂点のまま次の段へ渡す(次の段の簡約は取り直した法線を属性に使う)。
		* false = 取り直しは発行するクラスタの見た目だけに使い、次の段は取り直す前の頂点(複製元)で簡約する。単体比較では true が 8 資産中 6 で良かった(§18.3)。
		*/
		bool attributeResolveFeedback{ true };
		/** クラスタ分割の方式(全段)。既定 Default = BuildMeshlets.cpp の定数に従う。診断の A/B 以外では変えない。 */
		MeshletClusterPartitioning clusterPartitioning{ MeshletClusterPartitioning::Default };
		/**
		* LOD0 だけのクラスタ分割(MeshletCookQuality.md §14 の段ごとの A/B)。Default = clusterPartitioning と同じ。
		* 例: clusterPartitioning = Spatial・これ = Greedy で「親の段だけ Spatial」、逆で「LOD0 だけ Spatial」。
		*/
		MeshletClusterPartitioning lod0ClusterPartitioning{ MeshletClusterPartitioning::Default };
		/**
		* 空間分割(meshopt_buildMeshletsSpatial)の min_triangles(0 = BuildMeshlets.cpp の定数 kSpatialMinTriangles。1〜128 に丸める)と
		* fill_weight(負 = 定数 kSpatialFillWeight)。§14 の掃引用。
		*/
		uint32_t spatialMinTriangles{ 0 };
		float spatialFillWeight{ -1.0f };
		/**
		* FillAware の分割候補の費用の重み(MeshletCookQuality.md §14.3)。費用 = SAH(親で正規化)+ fill × 分割で増えるクラスタ数の下限 +
		* connectivity × 切った頂点の割合(左右の両方に現れる頂点 ÷ 小さい側の頂点数)。
		*/
		float fillAwareFillWeight{ 1.0f };
		float fillAwareConnectivityWeight{ 0.0f };
		/** FillAware: 見積もりのクラスタ数がこれ以下の節は二分割をやめ、節の中を貪欲(meshopt_buildMeshlets)に詰めて葉にする。0 / 1 = 純粋な二分割。 */
		uint32_t fillAwareGreedyLeafClusters{ 0 };
		/**
		* テスト専用の固定(MeshletBoundaryPricing.md §4.1 の 5): 頂点ごとの meshopt_SimplifyVertex_Lock ビット(mesh.vertices と同じ長さ。短ければ
		* 残りは 0)。全段の lock の初期値に OR する = その頂点は簡約・部品の削除・sloppy で動かない。「簡約が止まる領域」をテストが決定的に作るための入口で、
		* cook ホストは渡さない(継ぎ目は固定しない = D1)。診断では lockedSubmeshBorder に数える。
		*/
		std::span<const unsigned char> pinnedVertexLock{};
	};
	void BuildMeshlets(RenderMeshData& mesh, const MeshletBuildOptions& options);

	/**
	* complex コリジョン(位置 weld 済みトライメッシュ)を頂点/インデックスから生成して焼き込む。
	* cook が kCollisionFlagUseComplexAsSimple のときだけ呼ぶ(それ以外は空のまま=チャンクも空)。
	*/
	void BuildComplexCollision(RenderMeshData& mesh);

	/** 書き出しオプション(Collision.md D3)。 */
	struct MeshWriteOptions final
	{
		/**
		* 描画データを出さない(Server profile)。頂点/index/meshlet/植生の bulk を空にし、
		* productFlags に kMeshProductFlagNoRenderData を立てる。bounds/subMeshes/既定マテリアル/物理は残す。
		*/
		bool stripRenderData{ false };
		/** ページ化してよいか(条件を満たすメッシュだけページ化される。MeshStreaming.md §4.1)。 */
		bool enableStreaming{ true };
		uint32_t streamingRootBudgetBytes{ kMeshStreamingDefaultRootBudgetBytes };
		/** 失敗の理由(非 null なら書く)。 */
		std::string* outError{ nullptr };
	};

	/** RenderMeshData を .znasset へ書く(meta=Payload, 頂点/index=Bulk チャンク)。 */
	[[nodiscard]] bool WriteMeshAssetFile(const char8_t* path, const Guid& assetGuid, const RenderMeshData& mesh,
		const MeshWriteOptions& options = {});

	/** .znasset から RenderMeshData を読む(頂点/index は Bulk から)。view 読みの上のコピー(cook/テスト用)。 */
	[[nodiscard]] bool ReadMeshAssetFile(const char8_t* path, RenderMeshData& outMesh);

	/**
	* .znasset を**コピー無し**で読む(cook/テスト用の path 直読み)。payload/bulk のバイト列を out が
	* 所有し、view が型付きでそこを指す。検証(typeId/ProductVersion/stride/サイズ整合)は従来と同一。
	*/
	[[nodiscard]] bool ReadMeshAssetFile(const char8_t* path, LoadedRenderMesh& outMesh);

	struct AssetFileHeader;

	/**
	* 読み込み済みの header+payload から読む(**ランタイム経路**)。ResourceManager が既に読んだ
	* payload を使い回し、ファイルを再オープンしない(旧経路は同一ファイルの二重読みだった)。
	* payload は **所有権ごと** outMesh へ move する(コピー無し。view はその blob 内を指す)。
	* bulk チャンクだけ path から読む。検証は path 版と同一(真実は 1 本)。
	*/
	[[nodiscard]] bool ReadMeshAsset(
		const AssetFileHeader& header, ProductStorage&& payload, const char8_t* path,
		LoadedRenderMesh& outMesh);
}
