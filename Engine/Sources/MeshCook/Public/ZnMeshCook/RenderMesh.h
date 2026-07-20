#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>
#include <vector>

namespace zen
{
	class MeshDescriptor;

	/** 描画用頂点(インターリーブ, 32B)。bindless vertex-pulling で読む。 */
	struct StaticMeshVertex final
	{
		float position[3];
		float normal[3];
		float uv[2];
	};
	static_assert(sizeof(StaticMeshVertex) == 32);

	/** マテリアルスロット単位の描画範囲。 */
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
	// GPU セクションへ memcpy 1:1(meshlet バッファの cull-info 区画)。
	static_assert(sizeof(MeshletCullInfo) == 48);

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

		// slot 順の既定マテリアル(cook 引数由来=C# StaticMeshAsset.Materials の永続順。index=materialSlot)。
		std::vector<Guid> defaultMaterials;
	};

	/** mesh アセットの型 ID(payload ルート型キー)。 */
	inline constexpr uint32_t kStaticMeshAssetTypeId{ 0x4853544Du }; // 'MTSH'

	/**
	* メッシュ product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手/読み手とも native(WriteMeshAssetFile=ProductBlobBuilder / ReadMeshAssetFile=ProductBlobView)。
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

		ZNPROPERTY(Field = 4)  float boundsMinX{ 0.0f };
		ZNPROPERTY(Field = 5)  float boundsMinY{ 0.0f };
		ZNPROPERTY(Field = 6)  float boundsMinZ{ 0.0f };
		ZNPROPERTY(Field = 7)  float boundsMaxX{ 0.0f };
		ZNPROPERTY(Field = 8)  float boundsMaxY{ 0.0f };
		ZNPROPERTY(Field = 9)  float boundsMaxZ{ 0.0f };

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
	};

	/**
	* MeshDescriptor → 描画用メッシュへ変換する。
	* faceVertex を頂点とし(法線/UV の分割を保持)、polygon を fan 三角形化、polygon group を submesh にする。
	*/
	[[nodiscard]] RenderMeshData BuildRenderMesh(const MeshDescriptor& mesh);

	/**
	* メッシュレットと LOD チェーンを生成して <paramref name="mesh"/> に焼き込む(cook 時に呼ぶ)。
	* - サブメッシュ単位で meshlet 化する(meshlet はマテリアルスロットを跨がない)
	* - LOD は各段でサブメッシュ index を目標半減まで簡約(meshopt_simplify)し、段ごとに meshlet 化。
	*   簡約が進まなくなったら打ち切る(小さいメッシュは LOD0 のみ)
	* 既存の meshlet データは破棄して作り直す。頂点/インデックス/サブメッシュは変更しない。
	*/
	void BuildMeshlets(RenderMeshData& mesh);

	/** RenderMeshData を .znasset へ書く(meta=Payload, 頂点/index=Bulk チャンク)。 */
	[[nodiscard]] bool WriteMeshAssetFile(const char8_t* path, const Guid& assetGuid, const RenderMeshData& mesh);

	/** .znasset から RenderMeshData を読む(頂点/index は Bulk から)。 */
	[[nodiscard]] bool ReadMeshAssetFile(const char8_t* path, RenderMeshData& outMesh);
}
