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
#include <cstdint>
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
	* 三角形列 from の標本点(頂点・辺の中点・重心)から三角形列 to の面までの距離の最大(片方向。MeshletCookQuality.md §7 の診断用)。
	* 「標本上の最大距離」で上界ではない。index はどちらも mesh.vertices を指す。どちらかが空なら 0。
	*/
	[[nodiscard]] float MaxSampleDistanceToSurface(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const std::vector<uint32_t>& to);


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
	* 階層カリングの木のノード(48 B。Docs/Design/MeshletHierarchyCull.md §2.1)。DAG の段ごとの木を深さ優先の前順に並べ、
	* skip = 部分木の次のノード番号(スタック無しで辿れる)。葉 = 1 グループ(memberCount > 0。球 = members の parent 球、
	* maxParentError = members の parentError、minSelfError = members の lodError の最小)。内部ノード = memberCount 0、
	* 球は子の球を全部包み、maxParentError は子の最大・minSelfError は子の最小。球は members の LOD 球も包む(グループの球の作り方)。
	* 根のクラスタ(グループに属さない)は最後の木 = maxParentError = FLT_MAX の葉 1 枚(常に残る)。
	*/
	struct MeshletHierarchyNode final
	{
		float center[3]{ 0.0f, 0.0f, 0.0f };
		float radius{ 0.0f };
		float maxParentError{ 0.0f };
		float minSelfError{ 0.0f }; // 下のクラスタの lodError の最小(これの投影の下限が閾値を超えたら下は全部粗すぎる)
		uint32_t skip{ 0 };
		uint32_t memberOffset{ 0 };
		uint32_t memberCount{ 0 };
		uint32_t _pad[3]{ 0, 0, 0 };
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
		inline constexpr uint32_t kFormatVersion{ 2 }; // 2 = 48 B のノード(minSelfError 付き)
		/** 木の数の上限(走査のシェーダが段の生存をグループ共有メモリ 32 語で持つ。DAG は最大 12 段 + 根の葉)。 */
		inline constexpr uint32_t kMaxTrees{ 32 };
		/** ノード列の先頭(語)。 */
		[[nodiscard]] constexpr uint32_t NodesWordOffset(const uint32_t levelCount) noexcept
		{
			return (kHeaderWords + levelCount + 1u + 3u) & ~3u;
		}
	}

	/**
	* 階層カリングの木(meshlet_hierarchy の詰め方)の不変条件を検証する(ロード時とテスト。MeshletHierarchyCull.md §4):
	* 大きさ、段の木の範囲、skip が部分木の次を指す、内部ノードの球が子を包み誤差が子の最大以上、葉のメンバーが全クラスタちょうど 1 回。
	* cullInfo(クラスタ番号並列。空 = 省く)を渡すと葉とメンバーの対応も見る: 根のクラスタの葉(誤差 = FLT_MAX)のメンバーは
	* 親が無い、それ以外の葉のメンバーは parentError ≤ 葉の誤差で、parent 球が葉の球に入る(= 葉を捨ててもメンバーは切り口に入らない)。
	* 崩れていれば false と理由(静的な文字列)。
	*/
	[[nodiscard]] bool ValidateMeshletHierarchy(Span<const uint32_t> words, uint32_t clusterCount, const char** outReason = nullptr,
		Span<const MeshletCullInfo> cullInfo = {});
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
		inline constexpr uint32_t kCount{ 15 };
		/** レンダー CPU グループ(GPU 化後に evict 可)。ページ本体は CPU に載らないので含めない。 */
		[[nodiscard]] constexpr bool IsRenderChunk(uint32_t index) noexcept
		{
			return index <= kMeshletCullInfo || index == kFoliage || index == kStreamingRoot || index == kStreamingFallbackIndices
				|| index == kVertexAttributes || index == kMeshletHierarchy;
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
	struct MeshletBuildOptions final
	{
		bool aggregateGeometry{ false };
		bool sloppyFallback{ true };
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
