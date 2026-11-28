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
#include <string_view>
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
		ZNPROPERTY()
		uint32_t firstIndex{ 0 };

		ZNPROPERTY()
		uint32_t indexCount{ 0 };

		ZNPROPERTY()
		uint32_t materialSlot{ 0 };
	};

	/** simple コリジョンの凸包 1 個の点/インデックス範囲(collisionHullPoints / collisionHullIndices 内)。 */
	ZNSTRUCT(Product)
	struct CollisionHullRange final
	{
		ZNPROPERTY()
		uint32_t pointOffset{ 0 };

		ZNPROPERTY()
		uint32_t pointCount{ 0 };

		/** ワイヤ可視化用の三角形リスト範囲(index はハルローカル 0..pointCount-1。物理は点だけを使う)。 */
		ZNPROPERTY()
		uint32_t indexOffset{ 0 };

		ZNPROPERTY()
		uint32_t indexCount{ 0 };
	};

	/** 凸包の点(メッシュローカル空間)。 */
	ZNSTRUCT(Product)
	struct CollisionHullPoint final
	{
		ZNPROPERTY() float x{ 0.0f };
		ZNPROPERTY() float y{ 0.0f };
		ZNPROPERTY() float z{ 0.0f };
	};

	// メッシュレットの上限(GPU 側シェーダのデコードと共有する契約)。
	// 三角形は meshoptimizer の制約で 4 の倍数であること。ローカル頂点 index は 0..63 = u8 に収まる。
	// 128v/128t: 三角形 index は VisBuffer payload の 7bit(0..127)にちょうど収まる最大サイズ。
	// 64v/124t からの引き上げは DAG の深さ/収束と粗 LOD の fill rate を改善する
	// (Bevy 0.15 実測: 大クラスタ化で DAG 段数が理論値に到達・粗段 fill 20→76%。Capcom も 128t 採用)。
	inline constexpr uint32_t kMeshletMaxVertices{ 128 };
	inline constexpr uint32_t kMeshletMaxTriangles{ 128 };
	// §114.12: クラスタの頂点数の上限の最大。ヘッダ(StaticMeshMeshlet::counts)の頂点数は 8 bit なので 255。シェーダの配列(MeshletGpuScene.slang の
	// kMeshletMaxVertices = 256)と MS の出力(D3D12 の上限 256)はこれを受けられる。cook は MeshletBuildOptions::maxClusterVertices(既定 kMeshletMaxVertices)で選ぶ。
	inline constexpr uint32_t kMeshletMaxVerticesLimit{ 255 };

	/** メッシュレット 1 個(32B・GPU セクションへ 1:1 でアップロードする)。bounds はメッシュローカル空間。 */
	struct StaticMeshMeshlet final
	{
		float center[3];
		float radius;
		uint32_t coneAxisCutoff; // s8 axis.x | axis.y<<8 | axis.z<<16 | cutoff<<24(backface cone)
		uint32_t vertexOffset;   // meshletVertices への要素 offset
		uint32_t triangleOffset; // meshletTriangles への要素 offset
		// vertexCount | triCount<<8 | slotField<<16。slotField < 0xFF00 = 単一材質の slot、>= 0xFF00 = 多材質(下位 8 bit = 範囲数 2..64)で、
		// 三角形語の直後に範囲表 {slot:16 | firstTri:8 | triCount:8} × 範囲数(slot 昇順・連続・全三角形を覆う。三角形は slot 順)
		// (Docs/Design/MeshletMultiMaterialClusters.md F1 / F2)。
		uint32_t counts;
	};
	// GPU セクションへ memcpy 1:1(bulk チャンク)。フィールド追加はレイアウト契約の変更=schema 昇版。
	static_assert(sizeof(StaticMeshMeshlet) == 32);

	// 多材質クラスタ(MeshletMultiMaterialClusters.md F1 / F2。GPU 側 MeshletGpuScene.slang と一致する契約)。
	inline constexpr uint32_t kMeshletMultiMaterialTag{ 0xFF00u };    // slotField >= これ = 多材質
	inline constexpr uint32_t kMeshletMaxMaterialSlot{ 0xFEFFu };     // 単一材質の slot・範囲表の slot の上限(超えたら cook 失敗)
	inline constexpr uint32_t kMeshletMaxMaterialRanges{ 64 };        // 1 クラスタの範囲数の上限(超えたら cook 失敗)

	/** 範囲表の 1 項(三角形区画の語 = slot | firstTriangle<<16 | triangleCount<<24)。 */
	struct MeshletMaterialRange final
	{
		uint32_t slot{ 0 };
		uint32_t firstTriangle{ 0 };
		uint32_t triangleCount{ 0 };

		friend bool operator==(const MeshletMaterialRange&, const MeshletMaterialRange&) = default;
	};
	[[nodiscard]] constexpr uint32_t PackMeshletMaterialRange(const MeshletMaterialRange& range) noexcept
	{
		return (range.slot & 0xFFFFu) | (range.firstTriangle & 0xFFu) << 16 | (range.triangleCount & 0xFFu) << 24;
	}
	[[nodiscard]] constexpr MeshletMaterialRange UnpackMeshletMaterialRange(const uint32_t word) noexcept
	{
		return MeshletMaterialRange{ word & 0xFFFFu, (word >> 16) & 0xFFu, word >> 24 };
	}
	[[nodiscard]] constexpr bool MeshletIsMultiMaterial(const StaticMeshMeshlet& meshlet) noexcept { return (meshlet.counts >> 24) == 0xFFu; }
	/** 範囲表の語数(単一材質 = 0)。三角形区画でクラスタが占める語数 = 三角形数 + これ。 */
	[[nodiscard]] constexpr uint32_t MeshletMaterialTableWords(const StaticMeshMeshlet& meshlet) noexcept
	{
		return MeshletIsMultiMaterial(meshlet) ? (meshlet.counts >> 16) & 0xFFu : 0u;
	}
	/** 単一材質クラスタの slot(多材質なら呼ばない)。 */
	[[nodiscard]] constexpr uint32_t MeshletSingleMaterialSlot(const StaticMeshMeshlet& meshlet) noexcept { return meshlet.counts >> 16; }

	/**
	* クラスタの三角形と slot(三角形並列)を slot 順に**安定**に並べ替え、範囲表を作る(MeshletMultiMaterialClusters.md K6。cook の発行と
	* テストが使う純関数)。triangles = 三角形ごとに 3 語(局所 index など。中身は見ない)。1 材質なら ranges は 1 項(表は書かない)。
	*/
	struct MeshletMaterialTable final
	{
		std::vector<uint32_t> triangles;          // 並べ替え後(3 語 / 三角形)
		std::vector<uint32_t> triangleSlots;      // 並べ替え後
		std::vector<MeshletMaterialRange> ranges; // slot 昇順・連続・全体を覆う
	};
	[[nodiscard]] MeshletMaterialTable BuildMeshletMaterialTable(const std::vector<uint32_t>& triangles, const std::vector<uint32_t>& triangleSlots);

	/**
	* 三角形の同一性の引き(MeshletMultiMaterialClusters.md K5)。クラスタ化の出力三角形 → 入力三角形の対応を、順序付きの 3 つ組の多重集合で引く。
	* 引けなければ巡回 (b,c,a) / (c,a,b) も引く(鏡映 (a,c,b) は引かない = 表裏の面を区別)。1 回引くと 1 つ消費する。
	*/
	class MeshletTriangleIdentityIndex final
	{
	public:
		/** indices = 3 語 / 三角形の入力(三角形番号 = 位置 / 3)。 */
		explicit MeshletTriangleIdentityIndex(const std::vector<uint32_t>& indices);
		/** 引いて消費する。返り値 = 入力の三角形番号(引けなければ UINT32_MAX)。 */
		[[nodiscard]] uint32_t Take(uint32_t a, uint32_t b, uint32_t c);
		/** 全入力が消費されたか。 */
		[[nodiscard]] bool AllConsumed() const noexcept { return _remaining == 0; }

	private:
		struct Entry final
		{
			uint32_t a;
			uint32_t b;
			uint32_t c;
			uint32_t triangle;
		};
		[[nodiscard]] uint32_t TakeExact(uint32_t a, uint32_t b, uint32_t c);
		std::vector<Entry> _entries;       // (a,b,c) 昇順、同じ組は三角形番号の昇順
		std::vector<unsigned char> _taken; // _entries と並列
		size_t _remaining{ 0 };
	};

	/**
	* 範囲表の検査(MeshletMultiMaterialClusters.md F4。読み手 = ReadMeshAsset* / ReadSkinnedMeshAsset / ValidateMeshStreamingPage / cooked 監査)。
	* 単一材質の slot と印の付いたクラスタの表が不変条件(範囲数 2..64・表が区画の中・slot 昇順で重複なし・連続・Σ = triCount・全 slot ≤ maxSlot)
	* を満たすか。triangleWords = クラスタの triangleOffset が指す三角形区画(根ブロック / ページ / bulk)。triangleOffsetBase = 区画の先頭の
	* triangleOffset(ページは区画の先頭が 0 でない)。外れたら false と outError(null 可)。
	*/
	[[nodiscard]] bool ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet> headers, Span<const uint32_t> triangleWords, uint32_t triangleOffsetBase,
		uint32_t maxSlot, std::string* outError);

	/**
	* LOD 1 段ぶんのメッシュレット範囲(フラット配列 <see cref="RenderMeshData::meshlets"/> 内)。
	* LOD0 = 原メッシュ(error 0)。error はメッシュローカル空間の累積簡約誤差で、段が進むほど単調増加
	* (ランタイムがスクリーン空間誤差で LOD を選ぶための量)。
	*/
	ZNSTRUCT(Product)
	struct StaticMeshMeshletLod final
	{
		ZNPROPERTY()
		uint32_t meshletOffset{ 0 };

		ZNPROPERTY()
		uint32_t meshletCount{ 0 };

		ZNPROPERTY()
		float error{ 0.0f };
	};
	// GPU セクションへ memcpy 1:1(meshlet バッファの LOD テーブル区画)。
	static_assert(sizeof(StaticMeshMeshletLod) == 12);

	/**
	* クラスタ DAG の品質メトリクス(cook 産物から算出。テスト/METIS 要否判定の実測用)。
	* v3 の DAG は meshletLods が LOD0 単一エントリで、粗クラスタは meshlets 末尾に追記される
	* (レベル表は持たない)ため、深さではなく **DAG 構造そのもの**で品質を測る:
	*  - rootClusterCount: 親を持たないクラスタ数。完全収束 = 1(全体 DAG。従来経路 = 集合体・QEM などではサブメッシュ数)。
	*    大きい = 簡約が早期停滞して鎖が細切れ(Bevy 0.16 が METIS で潰した症状)。
	*  - dagRatio: 追記された粗クラスタ数 / LOD0 数。半減を繰り返す理想 DAG は ≈1.0(幾何級数和)。
	*    0 に近い = 粗レベルがほぼ無い(遠景で LOD0 を描く羽目になる)。
	*  - tinyMeshletCount / coarseFillRate: 微小クラスタと粗クラスタの充填率(細切れの検出)。
	*/
	struct MeshletDagMetrics final
	{
		uint32_t lod0MeshletCount{ 0 };
		uint32_t dagMeshletCount{ 0 };   // LOD0 より後に追記された粗クラスタ数
		uint32_t rootClusterCount{ 0 };  // parentError=∞(親なし)。理想 = 1(従来経路はサブメッシュ数)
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
	* 上と同じで、法線の項を「大きい方」の形にする(MeshletCookQuality.md §57。MeshletLod0NormalLength の GroupMeanEdge / GroupRadius)。
	* 標本点の誤差 = 相手の三角形ごとの max(距離, normalScale × normalLength × 法線の角度差 [rad]) の最小(角度は 75° で頭打ち)。normalLength はグループで 1 つ。
	*/
	[[nodiscard]] float MeshletLod0SampleErrorMaxForm(const RenderMeshData& mesh, const std::vector<uint32_t>& lod0, const std::vector<uint32_t>& output,
		size_t lod0MaxTriangles, float quantile, float normalScale, float normalLength);

	/**
	* 被覆(シルエット)の差(MeshletCookQuality.md §43)。参照の三角形列と出力の三角形列を 13 方向(軸 3・辺の対角 6・頂点の対角 4。正射影の被覆は
	* 符号で変わらないので ± は数えない)の正射影で、両方を包む矩形を長辺 resolution 画素の格子に切ってラスタ(画素中心の判定)し、
	* 「参照だけが覆う画素(失った被覆)」と「出力だけが覆う画素(増えた被覆)」から長さに換算する。どれも world 長。どちらかが空なら 0。
	* 標本上の値で上界ではない(1 画素より細い部品は画素中心に当たるかで数え落とす)。
	*/
	struct MeshletCoverageDeviation final
	{
		/** 失った画素から出力の被覆までの最遠距離と、増えた画素から参照の被覆までの最遠距離(画素中心の距離 − 0.5 画素)の、方向ごとの最大の最大。 */
		float hausdorff{ 0.0f };
		/** (失った面積 + 増えた面積)÷(参照の輪郭長 + 出力の輪郭長)÷ 2 の方向ごとの最大(= 輪郭の平均のずれ。細い棒が消えると半幅)。 */
		float areaPerPerimeter{ 0.0f };
		/** 診断: 失った面積 ÷ 参照の投影面積 の方向ごとの最大(0〜1)。 */
		float lostAreaFraction{ 0.0f };
	};
	[[nodiscard]] MeshletCoverageDeviation MeshletCoverageDeviationOf(const RenderMeshData& mesh, const std::vector<uint32_t>& reference,
		const std::vector<uint32_t>& output, uint32_t resolution);

	/**
	* cook 時の多方向レンダリングによる切り替えの重要度(MeshletCookQuality.md §45。opt-in・既定 Off)。
	* 資産(LOD0 = occluders)を N 方向(フィボナッチ球)の正射影で、長辺 resolution 画素の格子に深度 + 法線でラスタして持ち、
	* グループごとに「子の切り口(children)→ 親の切り口(output)」の切り替えで変わる画素を、資産の深度で隠れた分を除いて数える。
	* 画素の差の判定は実画の法線バッファの diff8 / diff32 と同じ(法線 × 127.5 の成分差 > 8 / > 32。被覆が変わって背景か別の面が見える画素は、
	* 見える面の法線と比べ、面が無ければ差)。
	*/
	struct MeshletViewImportance final
	{
		uint32_t directionsVisible{ 0 }; // 子の画素が 1 つでも見えた方向の数
		uint64_t coveredPixels{ 0 };     // 子が覆う画素(方向の和。隠れた分も含む)
		uint64_t visiblePixels{ 0 };     // 子の見える画素(方向の和)
		uint64_t perimeterPixels{ 0 };   // 見える子の被覆の輪郭(4 近傍で見える / 見えないが変わる辺の数。方向の和)
		uint64_t silhouettePixels{ 0 };  // 見える子の画素のうち、4 近傍に背景か明らかに遠い面(深度差 > eps)がある画素(方向の和)
		uint64_t diff8Pixels{ 0 };       // 切り替えで変わる画素(> 8。方向の和)
		uint64_t diff32Pixels{ 0 };      // 切り替えで変わる画素(> 32。方向の和)
		float pixelWorld{ 0.0f };        // 1 画素の world 長(資産の長辺 ÷ resolution。全方向で同じ)
		/** 露出 = visiblePixels ÷ coveredPixels(0〜1。被覆が無ければ 0)。 */
		[[nodiscard]] float Exposure() const { return coveredPixels != 0 ? static_cast<float>(static_cast<double>(visiblePixels) / static_cast<double>(coveredPixels)) : 0.0f; }
		/** 切り替えの差の長さ(world)= (diff8 + 4 diff32) ÷ 5 ÷ 輪郭長 × 画素(輪郭の平均のずれ。見えなければ 0)。 */
		[[nodiscard]] float LengthError() const
		{
			return perimeterPixels != 0 ? static_cast<float>((static_cast<double>(diff8Pixels) + 4.0 * static_cast<double>(diff32Pixels)) / 5.0
				/ static_cast<double>(perimeterPixels)) * pixelWorld : 0.0f;
		}
	};
	/**
	* 1 グループ分を独立に測る(テストと監査の入口。BuildMeshlets は同じ計算を資産の深度を 1 回作って回す)。occluders = 隠す面(LOD0 全体)、
	* children = 置き換える子の三角形、output = 親の三角形。directions = 方向数(フィボナッチ球)、resolution = 格子の長辺。
	* eps = 深度の比較のゆるみ(world。子 / 親が資産の深度より eps 以上奥なら隠れている)。
	*/
	[[nodiscard]] MeshletViewImportance MeshletViewImportanceOf(const RenderMeshData& mesh, const std::vector<uint32_t>& occluders,
		const std::vector<uint32_t>& children, const std::vector<uint32_t>& output, uint32_t directions, uint32_t resolution, float eps);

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
	/** ページ番号の「無い」(根にある。旧 cook の _pad1 では子無しも兼ねる)。 */
	inline constexpr uint32_t kMeshStreamingNoPage{ 0xFFFFFFFFu };
	/** 子グループ無し = LOD0。LeafMarker フラグ付き cook の MeshletCullInfo::_pad1 専用。 */
	inline constexpr uint32_t kMeshStreamingNoChild{ 0xFFFFFFFEu };
	/** ストリーミングヘッダ(根ブロック内・16 B)の flags: bit0 = ページ化メッシュ。 */
	inline constexpr uint32_t kMeshStreamingHeaderFlagPaged{ 1u << 0 };
	/**
	* flags bit1 = ヘッダの直後にクラスタの遮蔽の箱(MeshletOcclusionBox × クラスタ数)がある。ページ化は cook が根ブロックに立て
	* (clusterDataOffset = streamHeaderOffset + 16 + MeshletOcclusionBoxSectionBytes)、非ページ化は StaticMeshRenderResource が GPU バッファに立てる。
	*/
	inline constexpr uint32_t kMeshStreamingHeaderFlagClusterBoxes{ 1u << 1 };
	/** flags bit2 = childPage が「根にある子」と「子無し(LOD0)」を区別する。レコードのサイズは不変。 */
	inline constexpr uint32_t kMeshStreamingHeaderFlagLeafMarker{ 1u << 2 };
	/** 根ブロックの箱の区画の byte 数(クラスタ数 × 8 を 16 B 境界へ)。 */
	[[nodiscard]] constexpr uint64_t MeshletOcclusionBoxSectionBytes(const uint32_t clusterCount) noexcept
	{
		return (uint64_t{ clusterCount } * 8u + 15u) & ~uint64_t{ 15u };
	}

	/** ページ 1 つの表(product の payload に載る)。 */
	ZNSTRUCT(Product)
	struct MeshStreamingPage final
	{
		ZNPROPERTY() uint32_t dataOffset{ 0 };       // ページ本体(全ページ連結)の中の byte 位置(16 B 境界)
		ZNPROPERTY() uint32_t dataSize{ 0 };         // byte 数(<= kMeshStreamingPageBytes)
		ZNPROPERTY() uint32_t firstCluster{ 0 };     // このページのクラスタ(クラスタ番号は連続)
		ZNPROPERTY() uint32_t clusterCount{ 0 };
		ZNPROPERTY() uint32_t vertexRefCount{ 0 };   // 頂点参照 u32 の数(ページ先頭から)
		ZNPROPERTY() uint32_t triangleCount{ 0 };    // 三角形 u32 の数(頂点参照の直後)
		ZNPROPERTY() uint32_t vertexDataOffset{ 0 }; // ページ先頭から頂点(16 B)の区画までの byte 数(16 B 境界)
		ZNPROPERTY() uint32_t vertexCount{ 0 };
		ZNPROPERTY() uint32_t firstDependency{ 0 };  // dependencies の範囲(このページが常駐するのに要る、より粗いページ)
		ZNPROPERTY() uint32_t dependencyCount{ 0 };
	};

	/** 根ブロック内の区画の位置(byte。根ブロックの先頭から)。 */
	ZNSTRUCT(Product)
	struct MeshStreamingRootLayout final
	{
		ZNPROPERTY() uint32_t meshletViewOffset{ 0 };  // クラスタヘッダの先頭(= メッシュレット SRV の先頭。32)
		ZNPROPERTY() uint32_t lodsOffset{ 0 };
		ZNPROPERTY() uint32_t cullInfoOffset{ 0 };
		ZNPROPERTY() uint32_t streamHeaderOffset{ 0 };
		ZNPROPERTY() uint32_t clusterDataOffset{ 0 };  // 根の集合のクラスタデータ(頂点参照 → 三角形)
		ZNPROPERTY() uint32_t vertexDataOffset{ 0 };   // 根の集合の頂点(16 B 境界)
		ZNPROPERTY() uint32_t vertexCount{ 0 };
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
		Span<const float> subMeshUvDensity{}; // MeshProduct::subMeshUvDensity(UV0。空 = 不明)
		Span<const float> subMeshUv1Density{}; // MeshProduct::subMeshUv1Density(空 = 不明 / UV1 を持たない)
		Span<const float> subMeshBounds{}; // MeshProduct::subMeshBounds(サブメッシュごとに min xyz・max xyz の 6 個。空 = 不明)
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
		/**
		* cook が詰めた頂点ストリーム(kMeshProductFlagPackedVertexStream の製品。MeshVertexCompression.md 段 A)。空でなければ
		* vertices / foliage / vertexAttributes は空で、GPU へはこのバイト列をそのまま置く(頂点数 = packedVertexCount)。
		* fp32 が要る道具は DecodePackedMeshVertexStream で復号する。
		*/
		Span<const std::byte> packedVertexStream{};
		uint32_t packedVertexCount{ 0 };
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
		ZNPROPERTY()
		uint32_t vertexCount{ 0 };

		ZNPROPERTY()
		uint32_t indexCount{ 0 };

		/** sizeof(StaticMeshVertex)。不一致 = 頂点レイアウト契約が違う(読み手が拒否)。 */
		ZNPROPERTY()
		uint32_t vertexStride{ 0 };

		// Field 6..9 は旧 boundsMin/Max の成分散らし(tombstone)。
		ZNPROPERTY()  Vector3f boundsMin{};
		ZNPROPERTY()  Vector3f boundsMax{};

		ZNPROPERTY()
		ProductSpan<StaticMeshSubMesh> subMeshes{};

		/** LOD 範囲テーブル(空 = meshlet 無し=レガシー描画へフォールバック)。 */
		ZNPROPERTY()
		ProductSpan<StaticMeshMeshletLod> meshletLods{};

		ZNPROPERTY() uint32_t meshletCount{ 0 };
		ZNPROPERTY() uint32_t meshletVertexCount{ 0 };
		ZNPROPERTY() uint32_t meshletTriangleCount{ 0 };
		ZNPROPERTY() uint32_t meshletCullInfoCount{ 0 };

		//--- bulk チャンク参照(BulkIndex 行番号)---
		ZNPROPERTY() uint32_t vertexChunk{ 0 };
		ZNPROPERTY() uint32_t indexChunk{ 0 };
		ZNPROPERTY() uint32_t meshletChunk{ 0 };
		ZNPROPERTY() uint32_t meshletVertexChunk{ 0 };
		ZNPROPERTY() uint32_t meshletTriangleChunk{ 0 };
		ZNPROPERTY() uint32_t meshletCullInfoChunk{ 0 };

		/** slot 順の既定マテリアル(永続 Materials 順。index = StaticMeshSubMesh.materialSlot)。 */
		ZNPROPERTY() ProductSpan<Guid> defaultMaterials{};

		//--- simple コリジョン(エディタ生成の凸包群。空 = 未生成=トライメッシュ複雑コリジョンのみ)---
		// ソース(C# StaticMeshAsset.CollisionHulls)が真実で、cook はここへ詰め替えるだけ。
		// ハル表(範囲)は小さいので payload 内 span。点列は物理 bulk(Field 34/35。描画と独立に常駐/解放)。
		// Field 24 = 旧 collisionHullPoints(payload 内 span)の tombstone。
		ZNPROPERTY() ProductSpan<CollisionHullRange> collisionHulls{};
		ZNPROPERTY() ProductSpan<uint32_t> collisionHullIndices{}; // ハルローカル三角形リスト(可視化用)

		/** コリジョン設定フラグ(kCollisionFlag*)。 */
		ZNPROPERTY() uint32_t collisionFlags{ 0 };

		//--- complex コリジョン(UseComplexAsSimple のときだけ cook が生成する専用トライメッシュ。
		//    位置 weld 済み=レンダー頂点より小さく、レンダー CPU の evict と独立に常駐する)---
		ZNPROPERTY() uint32_t complexPositionCount{ 0 };
		ZNPROPERTY() uint32_t complexIndexCount{ 0 };
		ZNPROPERTY() uint32_t complexPositionChunk{ 0 }; // BulkIndex 行番号(=6)
		ZNPROPERTY() uint32_t complexIndexChunk{ 0 };    // BulkIndex 行番号(=7)

		/** 植生頂点ストリーム(FoliageVertexData × vertexCount。0 = 植生でない)。Foliage.md M3。 */
		ZNPROPERTY() uint32_t foliageVertexCount{ 0 };
		ZNPROPERTY() uint32_t foliageChunk{ 0 };         // BulkIndex 行番号(=8)

		//--- コリジョン方針・物理 bulk(Collision.md §3-2)---
		/** 既定コリジョン方針(CollisionDefaultPolicy。配置側が AssetDefault のときの解決先)。 */
		ZNPROPERTY() uint32_t collisionDefault{ 0 };
		/** 凸包点列(CollisionHullPoint × count)。物理 bulk = 描画 bulk と独立に常駐/解放。 */
		ZNPROPERTY() uint32_t collisionHullPointCount{ 0 };
		ZNPROPERTY() uint32_t collisionHullPointChunk{ 0 }; // BulkIndex 行番号(=9)
		/** 物理 bulk + フラグ + 既定方針の内容ハッシュ(ComputeCollisionHash。形状キャッシュの世代キー)。 */
		ZNPROPERTY() uint64_t collisionHash{ 0 };
		/** kMeshProductFlag*(bit0 = 描画データ無し = Server profile の strip)。 */
		ZNPROPERTY() uint32_t productFlags{ 0 };
		/**
		* サブメッシュごとの **UV0** の密度(subMeshes と同じ index。物体空間 1 単位あたりの uv0 の単位数。
		* ComputeSubMeshUvDensity)。テクスチャストリーミングの見積もりが「画面 1px に何テクセル載るか」を出すのに使う。
		* 0 = 不明(UV 退化等)。空 = 算出しない書き出し(見積もりは近似へフォールバック)。
		*/
		ZNPROPERTY() ProductSpan<float> subMeshUvDensity{};
		/**
		* サブメッシュごとの **UV1** の密度(ComputeSubMeshUv1Density。0 = 不明 / UV1 を持たない)。UV0 と混ぜない: どちらを使うかは
		* マテリアルがテクスチャごとに知っている(MaterialProductTexture::uvSetMask)。UV1 がライトマップ用で潰れた面を持つメッシュでも、
		* UV0 で読むテクスチャの要求が引っ張られない。
		*/
		ZNPROPERTY() ProductSpan<float> subMeshUv1Density{};
		/**
		* サブメッシュごとの箱(ComputeSubMeshBounds。サブメッシュ 1 つにつき min xyz・max xyz の 6 個。物体空間)。
		* 見積もりの距離と視錐台の判定を、メッシュ全体ではなくそのテクスチャを使う部分で取る(大きなメッシュの近い端に全体が引っ張られない)。
		* 三角形の無いサブメッシュは min > max(= 不明。メッシュ全体の箱を使う)。
		*/
		ZNPROPERTY() ProductSpan<float> subMeshBounds{};

		//--- ページ化メッシュ(productFlags の kMeshProductFlagPaged。MeshStreaming.md §4.7)---
		// LOD0 の頂点/index/メッシュレット群(Field 1/2/12..21)は 0 で、描画はこれらを使う。bulk は全部 CAS。
		ZNPROPERTY() ProductSpan<MeshStreamingPage> streamingPages{};
		ZNPROPERTY() ProductSpan<uint32_t> streamingDependencies{};
		ZNPROPERTY() ProductSpan<StaticMeshSubMesh> streamingFallbackRanges{};
		ZNPROPERTY() MeshStreamingRootLayout streamingRoot{};
		ZNPROPERTY() uint32_t streamingClusterCount{ 0 };
		ZNPROPERTY() uint32_t streamingRootClusterCount{ 0 };
		ZNPROPERTY() uint32_t streamingFallbackVertexCount{ 0 };
		ZNPROPERTY() uint32_t streamingFallbackIndexCount{ 0 };
		ZNPROPERTY() Vector3f streamingPositionBias{};
		ZNPROPERTY() float streamingPositionStep{ 0.0f };
		ZNPROPERTY() uint32_t streamingRootChunk{ 0 };          // BulkIndex 行番号(=10)
		ZNPROPERTY() uint32_t streamingFallbackIndexChunk{ 0 }; // (=11)
		ZNPROPERTY() uint32_t streamingPageChunk{ 0 };          // (=12)
		ZNPROPERTY() uint32_t streamingLod0VertexCount{ 0 };    // 統計用(元メッシュ)
		ZNPROPERTY() uint32_t streamingLod0TriangleCount{ 0 };

		/** 追加の頂点属性(StaticMeshVertexAttributes × vertexAttributeCount。0 = 持たない)。VertexColorUv1.md §2.3。 */
		ZNPROPERTY() uint32_t vertexAttributeCount{ 0 };
		ZNPROPERTY() uint32_t vertexAttributeChunk{ 0 }; // BulkIndex 行番号(=13)
		ZNPROPERTY() uint32_t vertexAttributeFlags{ 0 }; // kMeshVertexAttribute*

		/** 階層カリングの木(uint × meshletHierarchyWordCount。0 = 木なし)。MeshletHierarchyCull.md §2.1。 */
		ZNPROPERTY() uint32_t meshletHierarchyWordCount{ 0 };
		ZNPROPERTY() uint32_t meshletHierarchyChunk{ 0 }; // BulkIndex 行番号(=14)
	};

	/**
	* サブメッシュごとの **UV0** の密度(物体空間 1 単位あたりの uv0 の単位数)を求める。三角形ごとの
	* sqrt(UV 面積 / 物体空間の面積) を、面積で重み付けした **10 パーセンタイル(低密度側)**で代表させる。
	* 見積もりは密度で割る(画面上の UV 1 単位 = 1/密度 物体単位)ので、**密度が低い面ほど細かい mip が要る**。
	* 低密度側を採るのが細かさ優先の安全側(最小値にしないのは、UV が引き伸ばされた細い三角形 1 枚に全体が
	* 引っ張られないため)。結果は subMeshes と同じ長さ。面積を持つ三角形が無いサブメッシュは 0。
	*/
	[[nodiscard]] std::vector<float> ComputeSubMeshUvDensity(const RenderMeshData& mesh);

	/** サブメッシュごとの **UV1** の密度(求め方は UV0 と同じ)。UV1 を持たないメッシュは全部 0。結果は subMeshes と同じ長さ。 */
	[[nodiscard]] std::vector<float> ComputeSubMeshUv1Density(const RenderMeshData& mesh);

	/**
	* サブメッシュごとの箱(物体空間。サブメッシュ 1 つにつき min xyz・max xyz の 6 個 = 結果の長さは subMeshes × 6)。
	* そのサブメッシュの index が指す頂点だけから求める。三角形の無いサブメッシュは min = +大・max = −大(min > max = 不明)。
	*/
	[[nodiscard]] std::vector<float> ComputeSubMeshBounds(const RenderMeshData& mesh);

	/**
	* UV0 と UV1 の密度を 1 つにまとめる(どちらの UV で読むか分からないテクスチャ用)。両方が正 → 低い方(細かい mip を要求する側)、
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
	* - LOD0 はサブメッシュごとにクラスタ化する(LOD0 のクラスタは単一材質)
	* - LOD の DAG はメッシュ全体に 1 本(グループ → 目標半減まで簡約 → 再クラスタ化を段ごとに)。粗い段のクラスタは材質をまたぎ、三角形を
	*   材質順に並べた範囲表を持つ(MeshletMultiMaterialClusters.md)。集合体・QEM / Hoppe・段の差し替えの opt-in はサブメッシュごとの DAG のまま。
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
		uint64_t budgetGroupsLoosened{ 0 };   // §111 の配分で目標を 1/2 より緩めた(残す割合 > 0.55)グループ
		uint64_t budgetGroupsTightened{ 0 };  // §111 の配分で目標を 1/2 より締めた(残す割合 < 0.45)グループ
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
		//--- 位置の当てはめ(MeshletBuildOptions::positionFit。MeshletCookQuality.md §102)---
		uint64_t positionFitGroups{ 0 };            // 当てはめを行ったグループ(簡約が進み予算 > 0)
		uint64_t positionFitMovedPositions{ 0 };    // 動かした位置(位置の代表ごと)
		uint64_t positionFitAppendedVertices{ 0 };  // 動かした位置の複製として足した頂点
		double positionFitMaxMove{ 0.0 };           // 動かした距離の最大(world)
		double positionFitMoveSum{ 0.0 };           // 動かした距離の和(平均 = ÷ positionFitMovedPositions)
		double positionFitErrorBefore{ 0.0 };       // 当てはめの前の、出力の標本点から元の面(この段の入力)への距離の二乗平均の和(グループごとの値の和)
		double positionFitErrorAfter{ 0.0 };        // 同・後
		uint64_t attributeResolveSplitVertices{ 0 };    // 角を 2 つ以上の頂点に分けた(硬いエッジを作った)頂点。Refit では「組の数 − 入力の一意頂点」(共有の分割で増えた分)
		uint64_t attributeResolveMatchedExisting{ 0 };  // Refit: 既にある頂点(前の段の複製など)と法線 1° 未満で一致した組(reuseExisting が false なら複製を足した = 無駄な複製の数)
		uint64_t attributeResolveReusedExisting{ 0 };   // Refit: そのうち実際に既にある頂点を使った組(reuseExisting = true)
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
		uint64_t stepErrorFromCoverage{ 0 };  // 被覆(シルエット)の差の項(§43・opt-in)が下限として勝った / 足された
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
		//--- 多材質(MeshletMultiMaterialClusters.md K9。全体 DAG の経路だけで立つ)---
		uint64_t groupsMultiMaterial{ 0 };    // 入力の三角形が 2 材質以上のグループ(親を作れたかに依らない)
		uint64_t clustersMultiMaterial{ 0 };  // 範囲表を持つ(2 材質以上の)クラスタ
		uint64_t emittedMaterialRanges{ 0 };  // 発行したクラスタの範囲の和(単一材質 = 1。平均 = ÷ clusters)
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
		/** §41: HoppeSimplifySettings::errorCalibration が決めた資産の係数(LOD0 の三角形の面積の中央値 ÷ 平均)。None なら 0。 */
		double hoppeAreaSpread{ 0.0 };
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
		GraphCut,  // 境界の辺を最小にするグラフ分割(GraphPartition.h の BuildGraphCutClusters。三角形の双対グラフの再帰的な二分割。§53)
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
		/**
		* §101(opt-in・印 SG<k>): 段の誤差 = この段の入力(グループの三角形)と出力の両方向の標本誤差で、標本点の誤差 = min_t max(距離, k × L × 法線の角度差 [rad])、
		* L = グループの入力の平均辺長(= Lod0Sampled の GroupMeanEdge の形を LOD0 ではなく段の増分に使う)。属性の項の長さの基準を「三角形の辺」から
		* 「グループの大きさ」にする(UE の "assume most clusters draw at constant screen size" の読み)。辺の上限・部品の下限・不連続線のずれは Simplify と同じ順で掛け、
		* 積み方は groupErrorMax に従う(既定 max)。集合体では使わない。
		*/
		StepSampled,
	};

	/** Lod0Sampled の法線の項の形と局所の長さ(MeshletBuildOptions::lodErrorLod0NormalLength。MeshletCookQuality.md §57)。 */
	enum class MeshletLod0NormalLength : uint8_t
	{
		Triangle,      // 足し算の形・尺度 = 三角形の平均辺長(§24 の既定)
		GroupMeanEdge, // 大きい方の形・L = グループの平均辺長
		GroupRadius,   // 大きい方の形・L = グループの境界球の半径
	};

	/** cook 時の多方向レンダリングによる重要度の使い方(MeshletBuildOptions::viewImportance。MeshletCookQuality.md §45)。 */
	enum class MeshletViewImportanceMode : uint8_t
	{
		Off,
		Measure, // 測るだけ(誤差は変えない)
		Scale,   // 段の誤差 ^ (1 − p) × (scale × 長さ) ^ p(p = viewImportanceExponent)
		Length,  // scale × 長さ(段の誤差を置き換える)
		Rank,    // 費用の密度((diff8 + 4 diff32)÷ 減る三角形)の順で、見えるグループの間で段の誤差の値の集合を配り直す(値の集合は同じ。build の最後に 1 回)
	};

	/** 被覆(シルエット)の差の項の種類(MeshletBuildOptions::coverageErrorTerm。MeshletCookQuality.md §43)。 */
	enum class MeshletCoverageErrorTerm : uint8_t
	{
		Off,           // 入れない(既定)
		Hausdorff,     // MeshletCoverageDeviation::hausdorff(失った / 増えた被覆の相手までの最遠距離)
		AreaPerimeter, // MeshletCoverageDeviation::areaPerPerimeter(失った + 増えた面積 ÷ 輪郭長)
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
		Refit, // §51: 固定方向のラスタの観測で角ごとの法線を解き、損失の増分で共有(組)を予算まで併合し、組で解き直す(設定 = MeshletBuildOptions::refit)
		/**
		* §98: 元の面を見ず、角の法線 = その角の出力の三角形の面法線(面積の重み)として、同じ頂点の角を溶接の角度(= 硬い辺の角度)で
		* まとめる。LOD0 で分かれていたウェッジ(別の index)はそのまま分かれる = 元の硬い辺は保ち、粗い面の折れが角度を超えた所にだけ新しい
		* 硬い辺を作る。接線は元の接線を新しい法線へ直交化。「簡約後に法線を粗い面から計算し直す」簡約器の作り(Simplygon の公開文書の
		* NormalCalculation = 既定 on)を Zen で測るための opt-in(印 RN<角度>)。
		*/
		Geometric,
	};

	/** 法線の共有の選び直しと再最適化(MeshletAttributeResolve::Refit。MeshletCookQuality.md §51)。 */
	struct MeshletRefitSettings final
	{
		uint32_t directions{ 20 };   // 観測の正射影の方向数(フィボナッチ球)
		uint32_t resolution{ 256 };  // 1 方向の格子(正方形の一辺)。グループ単位の呼び出しは呼び手が小さくしてよい
		uint32_t iterations{ 500 };  // 当てはめの歩数(Adam。固定歩数 = 決定的)
		float learningRate{ 0.02f };
		float damping{ 0.05f };      // 減衰(初期の法線へ引き戻す重み)
		float budgetFactor{ 1.0f };  // 組の予算 = 入力が参照する頂点数 × これ(1 = 予算中立)
		bool reuseExisting{ false }; // 組の頂点を出すとき、既にある頂点(前の段が足した複製など。位置・UV・色・接線の w が同じで法線が reuseDegrees 未満)があればそれを使う(複製を足さない)
		float reuseDegrees{ 1.0f };  // 組の法線が元の頂点(または reuseExisting の既にある頂点)の法線とこの角度未満なら複製を足さずにその頂点を使う(= 予算と画質の交換)
		bool sharedSourceRaster{ false }; // DAG: 元の面(LOD0 全体)のラスタを資産ごとに 1 回作って全グループで共有する(グループごとの描き直しをしない)。resolution はその格子
		float depthTolerancePixels{ 2.0f }; // 共有ラスタの対応の深度の許容差(画素。段の誤差と大きい方)
		bool linearSolve{ false };        // 当てはめを線形最小二乗(正規化なし。共役勾配 linearIterations 回 → 正規化)にする(Adam の iterations 歩の代わり)
		uint32_t linearIterations{ 64 };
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

	/** 開いた縁・不連続線の拘束を、返す形の誤差(shapeError / error)へどう入れるか(MeshletCookQuality.md §38。順位・配置は常に重み付きの拘束)。 */
	enum class HoppeConstraintError : uint8_t
	{
		None,       // 入れない(§36 の修正 8 の前)
		Weighted,   // 拘束の値 ÷ 面の面積の和(boundaryWeight / seamWeight を含む。修正 8 = 既定)
		Unweighted, // 拘束の値 ÷ 拘束の重みの和(拘束の平面からの重み付き平均の距離の 2 乗。重みの倍率と縁の面積の割合を含まない)
	};

	/**
	* 法線・色の重みの長さの尺度(MeshletCookQuality.md §40)。
	* MeanEdge = 呼び出しの入力の平均辺長(従来)。GroupMeanArea = 入力の三角形の平均面積が groupMeanArea になるよう位置を s 倍した空間で、
	* 法線・色の重みを一定(normalScale / colorScale)にする。二次形式は全体が s⁴ 倍になるだけなので、元の空間で重みを
	* normalScale × √(平均面積 ÷ groupMeanArea) にしたのと同じ(縮約の順位・配置は同じ、返す誤差は ÷ s で元の長さ)。実装はこの等価な形。
	* UV の重みは密度(長さ / UV)で決まり、どちらでも変わらない。
	*/
	enum class HoppeScaleNormalization : uint8_t
	{
		MeanEdge,
		GroupMeanArea,
	};

	/**
	* 返す誤差に掛ける資産ごとの係数(MeshletCookQuality.md §41)。係数は LOD0 全体の三角形の面積の中央値 ÷ 平均 = r(一様な大きさで 1、
	* 小さな三角形が多いほど小さい)から cook 時に 1 回決める。縮約の順位・配置は変えない(返す誤差だけ)。
	* SpreadTotal = 返す誤差(error・shapeError・部品の削除の誤差)全体 × √r(長さの尺度を中央値の面積で測り直した比)。
	* SpreadAttribute = 属性の項だけ × r(法線・色の長さの尺度を √(中央値の面積) にした重みの 2 乗の比。reportedAttributeScale に掛ける)。
	*/
	enum class HoppeErrorCalibration : uint8_t
	{
		None,
		SpreadTotal,
		SpreadAttribute,
	};

	/** 属性の重みの尺度の基準(HoppeSimplifySettings::reference。valid = false なら呼び出しの入力から決める = 従来)。 */
	struct HoppeWeightReference final
	{
		bool valid{ false };
		double meanEdge{ 0.0 };   // 平均辺長
		double meanArea{ 0.0 };   // 三角形の平均面積(§40)
		double uvDensity{ 0.0 };  // 辺の 3D の長さの和 ÷ UV0 の長さの和
		double uv1Density{ 0.0 }; // UV1 の同じ値
	};

	/** 属性の重みの決め方(§19 の「重みの尺度」)。どれも「属性の差 1 単位 = 何の長さの形の誤差と同じ重さか」を局所の長さで決める。 */
	/** §115.2: 縮約 1 件の追跡(HoppeSimplifySettings::traceBox の中に端点がある縮約だけ記録。診断用)。 */
	struct HoppeCollapseTrace final
	{
		uint32_t order{ 0 };       // この呼び出しの中で何番目に適用した縮約か
		float a[3]{ 0, 0, 0 };     // 端点の位置(適用前)
		float b[3]{ 0, 0, 0 };
		float p[3]{ 0, 0, 0 };     // 新しい位置
		float cost{ 0 };           // 縮約の費用(キューの順位)
		float shape2{ 0 };         // 位置の二次形式の値
		float attribute2{ 0 };     // 属性の項
		float removed2{ 0 };       // 消した部品の項
		uint8_t placement{ 0 };    // 0 = 最適な位置、1 = 端点 a、2 = 端点 b、3 = 中点(p が一致した候補)
		uint8_t removal{ 0 };      // 1 = 縮約ではなく部品の削除
		uint32_t wedgesA{ 0 }, wedgesB{ 0 }; // 端点のウェッジ数(属性の分かれ方)
		// 最適な位置の門(ビット): 1 = a が Lock、2 = b が Lock、4 = a が Protect、8 = b が Protect、16 = a が線の上で辺が線に沿わない、32 = 同 b、
		// 64 = 最適解が近傍の箱・移動の上限で退避、128 = 最適解が三角形を裏返す、256 = 最適解を評価したが端点/中点より高かった、512 = optimalPlacement が無効。
		uint32_t optimalGate{ 0 };
		float optimalCost{ -1.0f }; // 最適解の候補の費用(評価できなかったら −1)
	};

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
		/**
		* 継ぎ目の拘束を掛ける辺の二面角の下限(度。MeshletCookQuality.md §110。変種の印 HSA<deg>。0 = 既定 = 全部の不連続線に掛ける)。
		* 回転体の輪のような浅い法線の割れ(§109: 街灯は位置の 90% が 10° 超で割れ、中央値 31°)は拘束せず、建物の角のような本当の硬い辺だけ残すための門。
		*/
		float seamConstraintMinDegrees{ 0.0f };
		/**
		* 継ぎ目の拘束を UV / 色 / UV1 の不連続線だけに掛ける(§110.5。変種の印 HSU。既定 false = 法線だけの不連続線にも掛ける)。
		* 法線だけの継ぎ目(回転体の輪・硬い辺)は、seamConstraintMinDegrees > 0 なら二面角の門を通る辺だけ拘束し、0 なら拘束しない。
		* UV の継ぎ目を外すと UV がずれて法線マップの画が変わる(c02 の壁 1 枚で diff8 360 → 8,496)ので UV は常に拘束する。
		*/
		bool seamConstraintUvOnly{ false };
		/**
		* memoryless(quadricUpdate = Memoryless)の作り直しで面ごとの二次形式をキャッシュする(MeshletCookQuality.md §112。Hoppe 1999 §6.1 の面のキャッシュ)。
		* 縮約に触れた面だけ計算し直す。結果は同じで時間だけ変わる。false は時間の A/B 用(変種の印 HNC)。
		*/
		bool memorylessFaceCache{ true };
		/**
		* memoryless の作り直しで、輪の位置の候補を積み直さない(§112.2。変種の印 HLZ。既定 false = 全部積み直す)。ヒープの候補は取り出すときに今の二次形式で評価し直す
		* (費用が上がっていれば積み直す)ので、費用が下がった候補が遅れて出る順序の誤差と引き換えに、縮約あたりの評価の回数を輪の辺の数 → kept の辺の数に減らす。
		*/
		bool memorylessLazyRequeue{ false };
		/**
		* memoryless の作り直しで積み直す候補を「kept の辺 + kept 周りの面の対辺(輪の中の辺)」に限る(§112.4。変種の印 HLR。既定 false = 輪の外へ出る辺も積み直す)。
		* Hoppe 本人の実装(MIT・MeshSimplify)の既定 affectpq = 2 と同じ範囲。輪の外の辺は取り出し時の再評価に任せる。memorylessLazyRequeue より優先。
		*/
		bool memorylessRequeueRingEdges{ false };
		// 法線を位置 p で解き直す。false = 組のウェッジのうち p に最も近いものの法線をそのまま使う(UV などの他の属性は解く)。
		bool solveNormals{ true };
		/**
		* §117.3(印 HUL): UV0 を二次形式で解かず、組のウェッジの UV を縮約する辺の上の位置(p を線分へ射影した係数)で線形補間する。
		* 組が片方の端点のウェッジしか持たない(継ぎ目で相手が別の組)ときはその UV のまま。解いた UV が UV チャートの外へ出て隣のチャートの
		* 模様を拾う(継ぎ目の上の頂点を動かしたとき)のを防ぐ。費用の評価も同じ UV で行う。false(既定)= 従来どおり解く。
		*/
		bool lerpUvs{ false };
		// 段階 ②: 端点に加えて最適な位置(と中点)を候補にする。false = 段階 ①(端点の候補だけ。採点と残す属性はウェッジごとの最適化)。
		// 最適な位置は、両端が動けて、開いた縁・不連続線の上の端点はその線に沿った辺(線の分岐でない)のときだけ候補にし、近傍の外・
		// 線分 ab から |ab| の半分より離れる・三角形が裏返る / 法線が 60° より回るなら採らない(端点・中点へ戻す)。
		bool optimalPlacement{ true };
		// 体積を保つ拘束(Hoppe 1999 §6.2)。最適な位置にだけ効く。
		bool preserveVolume{ true };
		/**
		* §116.16(診断・印 HSG): 縮約の位置の候補(端点 a / b・中点・最適解)のうち、a と b に触れる三角形の符号つき体積を減らす候補(局所の形が縮む側)を、
		* 減らさない候補が 1 つでもあれば捨てる(片側の体積の守り)。係数は無く、許容は |Σ N_f| × |ab| × 1e-3(= 辺の長さの 1/1000 の押し込み)。細い棒の被覆を
		* 保つための配置の規則で、順位の費用・返す誤差・属性の重みは変えない。preserveVolume の等式の拘束(最適解だけ)とは別。既定 false。
		*/
		bool shrinkGuard{ false };
		/**
		* §117.9(診断): 行った縮約ごとの(縮約後の三角形数, その縮約の費用)を HoppeSimplifyResult::costCurve に残す。
		* BuildMeshlets の段の中の配分(groupBudgetGlobal)が、グループをまたいで同じ費用のしきい値まで簡約するために使う。結果は変えない。
		*/
		bool recordCostCurve{ false };
		/**
		* §116.17(診断・印 HVO): 外へ増やす側の配置。(a) 最適解の体積の拘束を等式でなく不等式 Σ N_f·(p − v_f) ≥ 0 にする(縮む解にだけ等式を掛ける)、
		* (b) 両端が動ける辺では、端点を Σ N_f の向きへ動かして体積の変化を 0 にした位置も候補に足す(端点の近くに留まりつつ断面の面積を保つ)。
		* 順位の費用・返す誤差・属性の重みは変えない。既定 false。
		*/
		bool outwardPlacement{ false };
		/** §115.3(診断・印 HOL): 不連続線(継ぎ目・硬い辺)の上の端点でも、辺が線に沿っていなくても最適な位置の候補を試す(既定 false = 線に沿う辺だけ)。 */
		bool optimalAcrossLines{ false };
		/** §115.3(診断・印 HOL2): optimalAcrossLines を「両端が不連続線の上で、辺がどの線にも沿わない(線から線へ渡る = 帯の幅方向)」辺に限る。 */
		bool optimalAcrossLinesOnlyBetweenLines{ false };
		/** §115.2(診断): 端点がこの箱(メッシュ空間・min ≤ max のとき有効)の中にある縮約を HoppeSimplifyResult::traces に記録する。既定は無効(min > max)。 */
		float traceBoxMin[3]{ 1.0f, 1.0f, 1.0f };
		float traceBoxMax[3]{ 0.0f, 0.0f, 0.0f };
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
		// §38: 拘束を返す誤差へ入れる方式(§39 から Unweighted が既定。Hoppe 自体が opt-in なので既定の cook は変わらない)。
		HoppeConstraintError constraintError{ HoppeConstraintError::Unweighted };
		// §39 の診断(opt-in): 返す誤差(error)の属性の項の係数 k。返す値 = 形の項 + k × 属性の項(二次形式の値 ÷ 面積の和の段階で掛ける)。
		// 縮約の順位・配置・shapeError / attributeError は変えない(常に属性込み)。1 = 従来、0 = 形の項だけ。
		float reportedAttributeScale{ 1.0f };
		// §40 の診断(opt-in): 法線・色の重みの尺度(HoppeScaleNormalization)。groupMeanArea = 縮尺後の平均面積の定数 A0
		// (√3/4 ≈ 0.433 = 正三角形なら MeanEdge と同じ重み)。
		HoppeScaleNormalization scaleNormalization{ HoppeScaleNormalization::MeanEdge };
		float groupMeanArea{ 0.4330127f };
		// §41 の診断(opt-in): 返す誤差に掛ける資産ごとの係数(HoppeErrorCalibration)。BuildMeshlets が LOD0 から決める。
		HoppeErrorCalibration errorCalibration{ HoppeErrorCalibration::None };
		// §41: 返す誤差(error・shapeError・attributeError・partRemovalError)全体に掛ける係数。SpreadTotal のとき BuildMeshlets が √r を入れる。
		float reportedErrorScale{ 1.0f };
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
		* DAG をメッシュ全体で 1 本にする(MeshletMultiMaterialClusters.md K1。既定 true)。サブメッシュ境界を固定せず、粗い段のクラスタは材質を
		* またいで範囲表を持つ。false = 従来(サブメッシュごとの DAG + 境界の位置を全段で Lock)。集合体・QEM・Hoppe・段の差し替え(levelOverrideFile)は
		* この値に依らず従来経路(K8)。
		*/
		bool wholeMeshDag{ true };
		/**
		* simplifier = Hoppe でも全体 DAG を通す(既定 false = Hoppe は従来のサブメッシュごとの DAG。K8)。MeshletCookQuality.md §55 の「全部入り」の計測用 opt-in
		* (印 HWD)。Hoppe が足した頂点の材質は、簡約後の三角形の材質の多数決(角の候補が無ければグループの最多)で付く。
		*/
		bool wholeMeshDagForHoppe{ false };
		/**
		* LOD0 もメッシュ全体で 1 回のクラスタ化にする(MeshletMultiMaterialClusters.md 3b。既定 false = LOD0 はサブメッシュごと)。
		* LOD0 のクラスタも材質をまたいで範囲表を持つ。wholeMeshDag の経路でだけ効く。A/B 用の opt-in(変種の印 W)。
		*/
		bool lod0WholeMesh{ false };
		/**
		* 全体 DAG の材質の罰金の重み(MaterialSimplifyAttributes。slot の点 3 成分の属性の重み。0 = 罰金なし = 多数決だけ)。
		* 2 材質以上のグループの通常簡約だけに効く(1 材質のグループの簡約の入力は従来と同じ)。
		* 既定 0: c01 の掃引(0 / 0.5 / 1.0)で 0 が画質最良・GPU 時間は同じだった(MeshletMultiMaterialClusters.md §9.1)。
		*/
		float materialAttributeWeight{ 0.0f };
		/**
		* グループ化の重み(MeshletCookQuality.md §11): 前の段のグループ境界だった頂点を共有する隣接の重み = 1 + これ(通常の共有頂点は 1)。
		* 0 = 従来(meshopt_partitionClusters と同じ重み)。groupMinSharedVertices 未満しか共有しない隣接(角で触れるだけ)は相手にしない(0 = 切らない)。
		* 既定は両方 0(従来): Venice では境界の解放が 62% → 73% に増えても根・三角形・差分画素は変わらないか少し悪い(§11.3)。実験用の opt-in。
		*/
		uint32_t groupLockedBorderWeight{ 0 };
		uint32_t groupMinSharedVertices{ 0 };
		/**
		* §114.6(opt-in・印 GSW<k>): グループ化の隣接で、UV0 / 色 / UV1 の継ぎ目の位置の頂点に付ける重み(通常の共有頂点は 1)。0 = 継ぎ目の頂点は
		* 共有に数えない(継ぎ目だけで触れるクラスタは隣接しない = グループが継ぎ目で切れやすくなる)。既定 1 = 従来。
		*/
		uint32_t groupSeamVertexWeight{ 1 };
		/**
		* 隣接で併合しきれなかった小さいグループを、つながりなしに空間の近さで併合する(ClusterPartitionInput::spatialMerge。既定 true)。
		* false = 隣り合うクラスタだけでグループを作る(MeshletCookQuality.md §96 の比較用)。変種の印 NC。
		*/
		bool groupSpatialMerge{ true };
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
		* 色: c01 の掃引では 0 だけが画質を上げた(0.05〜0.5 は同じ水準)が、0 は頂点カラーの模様(縞)を粗い段で消す
		* (MeshVertexAttributes.SimplificationKeepsColorFeatures。VertexColorUv1.md §2.5 の約束)ので 0.5 のまま(2026-11-01 ユーザー判断)。
		* 法線は同じ掃引で 0.5 が最良(同じ画質で三角形が最少)。MeshletMultiMaterialClusters.md §9.1。
		*/
		float normalAttributeWeight{ 0.5f };
		float uv0AttributeWeight{ 0.25f };
		float colorAttributeWeight{ 0.5f };
		float uv1AttributeWeight{ 0.25f };
		/** 簡約に meshopt_SimplifyPermissive を付ける(継ぎ目をまたいで潰す)。false = meshoptimizer 既定の継ぎ目の扱い(継ぎ目の頂点は継ぎ目に沿ってだけ潰す)。§114.5 の実験(印 NP)。既定 true。 */
		bool simplifyPermissive{ true };
		/** 不連続線のずれの下限(MeshletDiscontinuityBound)。既定 Off(2026-10-13 から。Full = 段階 1 の挙動は実験・テスト用の opt-in)。 */
		MeshletDiscontinuityBound discontinuityBound{ MeshletDiscontinuityBound::Off };
		/**
		* 簡約に meshopt_SimplifyErrorClamped を付ける(MeshletCookQuality.md §7 E5 / §13.1 A2。meshoptimizer 1.3 以降)。既定 false。
		* 1.3 より古いヘッダでは付けられないので、true なら BuildMeshlets が stderr に警告を出して付けずに進む。
		*/
		bool simplifyErrorClamped{ false };
		/**
		* 継ぎ目(複製の間で UV0 / 色 / UV1 が違う位置)の頂点に meshopt_SimplifyVertex_Protect を付ける(MeshletCookQuality.md §95。既定 false)。
		* 簡約は Permissive(継ぎ目をまたぐ縮約を許す)なので、Protect の付いた頂点では継ぎ目をまたがない(公開の clusterlod.h の
		* attribute_protect_mask と同じ使い方)。法線の割れは対象にしない(属性の重みで抑える)。変種の印 PS。
		*/
		bool protectSeams{ false };
		/**
		* UV の島の中の法線の割れを滑らかにしてから作る(MeshletCookQuality.md §96。既定 false = LOD0 の見た目が変わる診断用)。
		* 同じ位置・同じ UV0(と色 / UV1 / 植生の欄 / 接線の向き)で法線だけが違う頂点の法線を平均し、接線を直交し直し、同じになった頂点を
		* 1 つに溶接する(UV の継ぎ目の割れは残す)。法線の割れがグループ境界と簡約の属性の誤差に効く分を見るための変種。変種の印 SN。
		*/
		bool softNormalsWithinCharts{ false };
		/**
		* グループの簡約(meshopt_simplifyWithAttributes。通常の経路と集合体の連結面)に meshopt_SimplifySparse を付ける(MeshletCookQuality.md §25)。
		* true(既定。2026-10-18 から)= グループが参照する頂点だけで位置を正規化する(メッシュの中の位置で簡約の誤差が変わらない。簡約も約 2 倍速い)。
		* false = 全頂点を渡す旧既定(meshoptimizer は渡した全頂点の範囲で位置を正規化するので、範囲の遠い側の部品で誤差が崩れる。§25.2)。比較用。
		*/
		bool simplifySparse{ true };
		/** 段の誤差の出どころ(MeshletLodErrorSource)。既定 Simplify = 従来。実験用の opt-in(§17.4)。 */
		MeshletLodErrorSource lodErrorSource{ MeshletLodErrorSource::Simplify };
		/**
		* 被覆(シルエット)の差の項(MeshletCookQuality.md §43。opt-in・既定 Off)。グループの簡約の後、出力と参照(coverageErrorFromLod0 = false:
		* 置き換える子の三角形 / true: グループが覆う LOD0 の範囲)を MeshletCoverageDeviationOf で比べ、Hausdorff / AreaPerimeter の値 ×
		* coverageErrorScale を段の誤差に入れる(coverageErrorAdd = false: 下限 = max(段の誤差, 項)/ true: 段の誤差 + 項)。§1 の式の
		* 辺の上限・部品の下限・不連続線のずれの後に掛ける(Meshopt / Hoppe の両方の経路。集合体では使わない)。簡約の結果(クラスタ)は変わらない。
		*/
		MeshletCoverageErrorTerm coverageErrorTerm{ MeshletCoverageErrorTerm::Off };
		bool coverageErrorFromLod0{ false };
		bool coverageErrorAdd{ false };
		float coverageErrorScale{ 1.0f };
		uint32_t coverageErrorResolution{ 128 };
		/**
		* cook 時の多方向レンダリングによる重要度(MeshletCookQuality.md §45。opt-in・既定 Off)。グループの簡約の後、MeshletViewImportance を
		* 測り(資産の LOD0 の深度は build の始めに 1 回作る)、段の誤差(§1 の式と被覆の項の後の absoluteError)を次のように変える:
		*   Measure: 測るだけ(誤差は変えない。viewImportanceRecords に記録)。
		*   Scale:   段の誤差 ^ (1 − p) × (viewImportanceScale × LengthError) ^ p(p = viewImportanceExponent。長さの幾何平均 = 既存の誤差に重要度の係数を掛ける)。
		*   Length:  viewImportanceScale × LengthError(画素差から逆算した長さに置き換える)。
		*   Rank:    build の最後に、費用の密度((diff8 + 4 diff32)÷ 減る三角形)の小さい順(子 → 親)で、見えるグループ(visiblePixels > 0)の間で
		*            累積誤差(groupError)の値の集合を配り直す(§29.4 / §44 の「表」と同じ作り方。訓練の視点の代わりに cook の方向)。見えないグループは
		*            そのまま。配った後に子 → 親で親 ≥ 子 × (1 + 1e-6) にそろえる。カリング情報(lodError / parentError)と dagGroups[].error を書き換える。
		* Scale / Length の係数は [viewImportanceMinFactor, viewImportanceMaxFactor] × 段の誤差に収める(見えないグループを只で粗くしない・過大にしない)。
		* 単調性は従来の積み方(子の最大 + 段 / max)のまま。簡約の結果(クラスタ)は変えない。集合体では使わない。
		*/
		MeshletViewImportanceMode viewImportance{ MeshletViewImportanceMode::Off };
		uint32_t viewImportanceDirections{ 32 };
		uint32_t viewImportanceResolution{ 256 };
		float viewImportanceExponent{ 0.5f };
		float viewImportanceScale{ 1.0f };
		float viewImportanceMinFactor{ 0.25f };
		float viewImportanceMaxFactor{ 4.0f };
		/** 診断の出力先(null 可): dagGroups と同じ並びでグループごとの計測値。Off 以外のとき書く。 */
		std::vector<MeshletViewImportance>* viewImportanceRecords{ nullptr };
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
		* Lod0Sampled の法線の項の形と局所の長さ(MeshletCookQuality.md §57)。Triangle(既定)= 上の足し算の形(尺度 = 三角形の平均辺長)。
		* GroupMeanEdge / GroupRadius = 標本点の誤差 = 相手の三角形ごとの max(距離, k × L × 法線の角度差 [rad]) の最小、L = グループ(この段の簡約の入力)の
		* 平均辺長 / グループの境界球の半径(グループで 1 つ = 資産をまたいで同じ尺度の長さ)。
		*/
		MeshletLod0NormalLength lodErrorLod0NormalLength{ MeshletLod0NormalLength::Triangle };
		/**
		* グループ誤差の積み方。true(既定・2026-11-07 ユーザー決定 = MeshletCookQuality.md §99)= max(子の最大, 段の誤差)、false = 子の最大 + 段の誤差
		* (2026-11-07 までの既定。変種の印 GS)。どちらも親 ≥ 子(単調)。max にすると同じ画質で主ビューの三角形 −6〜−12%・GPU −0.12〜−0.30 ms(§94)。
		* 誤差の値だけが変わる(簡約の形・頂点・ページは同じ)。同じ画質の T は 1.0 → 0.73(主ビュー)・2 → 1(影)= PipelineCommon.cpp の既定。
		*/
		bool groupErrorMax{ true };
		/**
		* グループ誤差の積み方の中間(MeshletCookQuality.md §94。変種の印 GA<a>)。max(子の最大, 段の誤差) + a × min(子の最大, 段の誤差)。
		* 1(既定)= 子の最大 + 段の誤差(従来の式をそのまま通す)、0 = groupErrorMax と同じ。groupErrorMax・集合体・LOD0 からの誤差のときは使わない。単調(親 ≥ 子)。
		*/
		float groupErrorMinWeight{ 1.0f };
		/**
		* 段に依存する誤差の係数(MeshletCookQuality.md §105。変種の印 LD<k>。opt-in・既定 0 = 掛けない)。DAG を組んだ後の後処理で、段 L のグループの誤差
		* (= 生成したクラスタの lodError・members の parentError)に (1 + k)^(L + 1) を掛ける。§104 の「同じ返す誤差でも粗い段ほど画の差が大きい」への補正。
		* 簡約の形・頂点・ページは変わらず誤差の値だけが変わる。親 ≥ 子の単調性は保つ(子のグループの誤差 ≤ 親のグループの誤差で、係数は段とともに増える)。
		*/
		float levelErrorGrowth{ 0.0f };
		/**
		* LOD0 のクラスタをまとめる最初の段(段 0 のグループ)だけの簡約の目標(残す三角形の割合。MeshletCookQuality.md §106。変種の印 FR<r>。
		* 0(既定)= 他の段と同じ kSimplifyTargetRatio = 0.5)。0.75 なら LOD0 と従来の親(0.5)の間の形状が段 1 になり、以後の段はそこから半分ずつ。
		* §104 の「LOD0 の次の段の誤差が 4T 以上の画素が 15〜52%」(間の段が無い)を確かめる実験用。グループの組み方・境界の固定は変えない。
		*/
		float firstLevelTargetRatio{ 0.0f };
		/**
		* 段の中で削減量を配分する(MeshletCookQuality.md §111。変種の印 GB<k>。0 = 既定 = 全グループ一律 1/2)。各グループを meshopt で 1/2 まで試しに簡約して誤差を測り、
		* 段の中央値 median に対し 0.5 × (median / err)^k を目標の割合(0.3〜0.75)にして、段全体の目標(入力の 1/2)は変えない。§108 の「グループをまとめるだけで −11 pt」を
		* グループの範囲(= 切り口の適応性)を変えずに取るための実験。
		*/
		float groupBudgetBalance{ 0.0f };
		/**
		* §117.9(診断・印 GQ): simplifier = Hoppe の段の中で、グループごとの目標を一律 1/2 にせず、**全グループ共通の費用のしきい値**まで簡約したときの三角形数にする
		* (段全体の合計は入力の 1/2 のまま。全体を 1 つの待ち行列で簡約したときの配分を、グループの範囲を変えずに取る)。各グループを 1/4 まで試しに簡約して
		* 費用の曲線を取り(結果は捨てる)、合計が 1/2 になるしきい値を二分探索する。割合は [0.25, 0.8] に丸める。cook の Hoppe の時間は約 2 倍。false(既定)= しない。
		*/
		bool groupBudgetGlobal{ false };
		/** 1 グループの目標クラスタ数(0 = 既定の 8。上限は目標 + 目標 / 3)。§20 のグループ境界の切り分け用の opt-in。 */
		uint32_t groupTargetClusters{ 0 };
		/**
		* グループ化を境界の辺を最小にするグラフ分割で行う(ClusterPartition.h の PartitionClustersGraphCut。MeshletCookQuality.md §53)。
		* false(既定)= 貪欲な併合(PartitionClustersWeighted)。隣接の重み(前の段の境界の重み・共有の少ない隣接の切り捨て)はどちらも同じ。
		*/
		bool graphCutGrouping{ false };
		/**
		* グラフ分割(GraphCut のクラスタ化・graphCutGrouping のグループ化)の二分割の実装(MeshletCookQuality.md §100)。0 = Own(自前の多段階法・§53)、
		* 1 = Metis(METIS 5.2。ZEN_WITH_METIS のビルドだけ)。GraphPartition.h の GraphPartitionBackend と同じ値(この header から含めない)。印 GCM / GGM。
		*/
		uint8_t graphPartitionBackend{ 0 };
		/** グループ化を METIS の k-way(PartitionGraphKway)で行う(印 GKM。graphCutGrouping かつ Metis のときだけ)。 */
		bool graphCutGroupingKway{ false };
		/**
		* 診断(MeshletCookQuality.md §69): グループの縁の頂点を固定しない(LockGroupBorders の印を捨てる。サブメッシュ境界などの permanentLock は残す)。
		* 隣のグループと頂点が食い違い、ひびが出てよい = 縁の固定がどれだけ画質当たりの三角形を損しているかを見るためだけ。既定 false。
		*/
		bool freeGroupBorders{ false };
		/**
		* 試作(MeshletCookQuality.md §69): 段のクラスタ数がこの値以下なら、その段の全クラスタを 1 つのグループにして簡約する(内部に縁が無い)。
		* 0(既定)= しない。
		*/
		uint32_t singleGroupBelowClusters{ 0 };
		/**
		* 診断(MeshletCookQuality.md §71): 資産ごとの誤差の係数の一覧ファイル(空 = しない。既定)。DAG のすべての段の誤差(lodError / parentError /
		* グループの誤差)に、その資産の係数を掛ける = 実行時の T を資産ごとに変えるのと同じ。形式は BuildMeshlets.cpp の LookupErrorScale。
		*/
		std::string errorScaleFile{};
		/**
		* 診断(MeshletCookQuality.md §116.12): 親を作れたグループごとに、段の誤差 stepError を決めた各項の値(簡約の返り値 / sloppy / 辺の上限 /
		* 消した部品 / 不連続線のずれ)と、入力 → 出力の実変化(形 = 両方向の標本距離・法線の角度差・面積)を 1 行ずつ追記するファイル(空 = しない。既定)。
		* 簡約の結果も誤差の値も変えない。形式は BuildMeshlets.cpp の AppendGroupTermDump。変種の印は `GT<path>`。
		*/
		std::string groupTermDumpFile{};
		/**
		* 診断(MeshletCookQuality.md §116.13・印 `FL<n>`): 段 n 未満のグループの誤差(= その generated の lodError と members の parentError)を 0 にする。
		* 実行時の切り口は親の誤差 0 ≤ T なので段 n 未満のクラスタは選ばれず、段 n の形(境界整合はグループ単位で保たれる)から始まる。簡約の結果・重み・
		* 段 ≥ n の記録誤差は変えない。0(既定)= しない。
		*/
		uint32_t forceLevelBelow{ 0 };
		/**
		* §116.17(診断・印 HLV<n>): simplifier = Hoppe のとき、段 n 未満のグループだけ Hoppe で簡約し、段 n 以上は meshoptimizer に戻す(段ごとの簡約器の混成)。
		* 0(既定)= 全段 Hoppe。HoppeShape の段の誤差は Hoppe で簡約したグループにだけ使う。
		*/
		uint32_t hoppeMaxLevel{ 0 };
		/**
		* §117(診断・印 HEM): simplifier = Hoppe で簡約したグループの段の誤差を、同じ入力・同じ目標・同じ重みで meshoptimizer に簡約させた返り値
		* (結果は捨てる)と Hoppe の形の誤差の大きい方にする。混成(hoppeMaxLevel)で Hoppe の段と meshoptimizer の段の誤差の尺度を揃えるため
		* (実行時の T は meshoptimizer の尺度で校正されている)。簡約の結果は変えない(誤差の値だけ)。false(既定)= しない。
		*/
		bool hoppeErrorFromMeshopt{ false };
		/** clusterPartitioning = GraphCut の充填の目標(GraphCutClusterSettings::fillTarget)。 */
		float graphCutFillTarget{ 1.0f };
		/**
		* simplifier = Hoppe で hoppe.quadricUpdate が Carry 以外のとき、連結成分(位置でつながった塊)の三角形数の平均がこれ以下のグループだけ
		* 元の面の二次形式を持ち越す(Carry。重みは LOD0 全体から決めた値)。他のグループは hoppe の設定のまま。0 = 使わない(既定)。
		* 小さな部品の多い資産(植木鉢)で段ごとの作り直しが損になる分を切り替える比較用の opt-in(MeshletCookQuality.md §21.4・§23)。
		* 持ち越しの入れ物は他のグループが簡約した頂点を知らない(その頂点は LOD0 の値か今の面から作る = 近似)。
		*/
		float hoppeCarrySmallPartsMeanTriangles{ 0.0f };
		/**
		* 元の三角形のうち LOD0 に残す割合(0 < x < 1 なら、サブメッシュごとに通常の簡約でこの割合まで落としてから LOD0 にする。1 = 全部)。
		* 資産の設定(C# StaticMeshAsset.Lod0KeepRatio → MeshCookHost)から来る。元が見た目に対して細かすぎる資産を最細段ごと軽くする
		* (UE の Nanite 設定 Keep Triangle Percent と同じ役。MeshletCookQuality.md §17.5・§116.6)。変種 LK<r> は診断用の一律上書き。集合体では使わない。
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
		/**
		* §102(opt-in・印 PF<k>): 段 1 以上の各グループで簡約の後、接続を固定したまま固定されていない頂点の位置を「出力の面の標本点から元の面(そのグループが覆う
		* LOD0)の最近点」への最小二乗で動かす(頂点を動かさない簡約 = 元の頂点の部分集合、が元の面から外れる分を取り戻す。§68・§84.4)。動かす量は位置の代表ごとに
		* positionFitBudget × その段の誤差まで(段の誤差・LOD 選択・球はそのまま)。動かした位置は複製を末尾へ足す(頂点は増える)。
		* Lock・開いた縁は動かさず、継ぎ目の複製は同じ位置として一緒に動く(ひび割れなし)。法線は動かさない(attributeResolve と組めば取り直す)。
		*/
		bool positionFit{ false };
		float positionFitBudget{ 1.0f };
		uint32_t positionFitIterations{ 4 };
		/** attributeResolve = Refit の設定(§51。Hoppe・meshoptimizer のどちらの出力にも掛かる。集合体・QEM は対象外)。 */
		MeshletRefitSettings refit{};
		/**
		* §52.2 C2-b(実験用・opt-in): 外から与えた粗いメッシュを DAG の 1 段として入れるファイル(空 = 使わない。書式は BuildMeshlets.cpp の
		* LoadLevelOverride)。変種の印 K<file>。段の誤差は Lod0Sampled(印 E)で測る前提。
		*/
		std::string levelOverrideFile{};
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
		* §114.12: 1 クラスタの一意頂点の上限(3..kMeshletMaxVerticesLimit)。三角形の上限(kMeshletMaxTriangles = 128)とは別。継ぎ目で頂点が分かれる資産は
		* 128 だと頂点で先に閉じて三角形が 90 枚前後しか入らない(Building で 60% のクラスタ)。255 にすると三角形 128 枚まで埋まりクラスタが減る。
		* 変種の印 MV<n>。既定は従来の 128。
		*/
		uint32_t maxClusterVertices{ kMeshletMaxVertices };
		/** §114.12: 1 クラスタの三角形の上限(4..kMeshletMaxTriangles)。Simplygon の既定 100 / 200 を試すための印 MT<n>。既定 128。 */
		uint32_t maxClusterTriangles{ kMeshletMaxTriangles };
		/** §115.2(診断): Hoppe の縮約の追跡の受け皿(null 可)。段・グループごとに hoppe.traceBox の中の縮約を足す。 */
		struct HoppeTraceEntry final
		{
			uint32_t level{ 0 };
			uint32_t group{ 0 };
			uint32_t inputTriangles{ 0 };
			uint32_t targetTriangles{ 0 };
			HoppeCollapseTrace trace{};
		};
		std::vector<HoppeTraceEntry>* hoppeTraceSink{ nullptr };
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
	* cook の変種(実験用。MeshletCookQuality.md §51.12。zen.exe の `--meshlet-variant <印>` と DagMatchCut テストが同じ解釈を使う)を設定へ当てる。
	* text = '+' 区切りの印。H = Hoppe 簡約器 / V3 = meshoptimizer(既定)/ R<係数> = 法線の Refit(組の予算係数)/ F0 = 解き直した頂点を次の段の簡約に渡さない /
	* X[<度>] = 既にある頂点の再利用(角度。既定 1)/ L = 当てはめを線形最小二乗に / S[<格子>] = 共有ラスタ(格子。既定 512)。
	* 知らない印があれば false(その印の前までは当たっている。呼び手は失敗にする = 黙って既定で焼かない)。空の text は true。
	*/
	[[nodiscard]] bool ApplyMeshletBuildVariant(MeshletBuildOptions& options, std::string_view text);
	/** 上の 1 印分。知らない印なら false(options は変えない)。 */
	[[nodiscard]] bool ApplyMeshletBuildVariantToken(MeshletBuildOptions& options, std::string_view token);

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
		/**
		* 非ページ化メッシュの頂点を GPU に置く形(16 B + 追加属性 8 B)で書く(MeshVertexCompression.md 段 A)。fp32(48 B + 12 B)は書かない。
		* false(既定)= 従来どおり fp32。cook(MeshCookHost)が立てる。テスト・プレビューの書き出しは fp32 のまま。
		*/
		bool packVertexStream{ false };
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
