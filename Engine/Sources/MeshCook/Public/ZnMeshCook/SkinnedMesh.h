#pragma once
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMesh/MeshElements.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>

namespace zen
{
	//==================================================================
	// SkinnedMesh / Skeleton / AnimClip の cook 産物(AssetSystemV2 product)
	//
	// アセット分割(glTF の skin 境界と同じ):
	//  - Skeleton     = アニメ骨格の定義のみ(joint 木+bind local TRS)。inverse bind は持たない
	//  - SkinnedMesh  = 頂点+メッシュレット(StaticMesh と同形)+ SkinBinding
	//                   (skin joint 列+inverse bind+ウェイト)。同一骨格でも body/服/装備で bind が
	//                   異なり得るため、bind はメッシュ側の所有
	//  - AnimClip     = 固定レートベイク済みトラック+ルートモーション別トラック
	// joint の識別は canonical path hash("root/spine_01/.../hand_l" の FNV-1a 64)。
	// 名前単体では左右の枝の同名 joint が衝突する実データがあるため、cook が重複をエラーにする。
	//==================================================================

	// アセット型 ID は正典型名から導出する(ZnAsset/AssetTypeNames.h。RenderMesh.h 経由で include 済み)。
	// AssetTypeIds::kSkeleton / AssetTypeIds::kSkinnedMesh / AssetTypeIds::kAnimClip。

	/**
	* ジョイント 1 個(product span 要素・56B フラット)。cook が親→子順(parentIndex < 自 index)へ
	* トポロジカルソート済みであることを保証する = ランタイムのモデル空間合成は先頭から 1 パス。
	* bind local TRS は参照ポーズ(クリップに欠けている joint のフォールバック)。
	*/
	ZNSTRUCT(Product)
	struct SkeletonJointProduct final
	{
		ZNPROPERTY(Field = 1)  uint64_t pathHash{ 0 };     // canonical path の FNV-1a 64
		ZNPROPERTY(Field = 2)  int32_t parentIndex{ -1 };  // -1 = ルート
		ZNPROPERTY(Field = 3)  uint32_t _reserved{ 0 };    // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 4)  float translationX{ 0.0f };
		ZNPROPERTY(Field = 5)  float translationY{ 0.0f };
		ZNPROPERTY(Field = 6)  float translationZ{ 0.0f };
		ZNPROPERTY(Field = 7)  float rotationX{ 0.0f };
		ZNPROPERTY(Field = 8)  float rotationY{ 0.0f };
		ZNPROPERTY(Field = 9)  float rotationZ{ 0.0f };
		ZNPROPERTY(Field = 10) float rotationW{ 1.0f };
		ZNPROPERTY(Field = 11) float scaleX{ 1.0f };
		ZNPROPERTY(Field = 12) float scaleY{ 1.0f };
		ZNPROPERTY(Field = 13) float scaleZ{ 1.0f };
	};

	/** Skeleton product(骨格は小さいので全て payload 直置き・bulk 無し)。 */
	ZNSTRUCT(Product)
	struct SkeletonProduct final
	{
		ZNPROPERTY(Field = 1) uint32_t jointCount{ 0 };

		ZNPROPERTY(Field = 2) ProductSpan<SkeletonJointProduct> joints{};

		/** joint 名を '\n' 連結した UTF-8(エディタ表示/デバッグ用。ランタイムは pathHash のみ)。 */
		ZNPROPERTY(Field = 3) ProductStringRef jointNames{};
	};

	/**
	* 頂点 1 個ぶんのスキンウェイト(16B・vertices と同 index の並列配列)。
	* joints は **skin-local index**(SkinnedMeshProduct.skinJointPathHashes への添字)。
	* weights は unorm16 で cook が Σ=65535 に正規化(上位 4 影響を選別して renorm)。
	*/
	struct SkinWeight final
	{
		uint16_t joints[4];
		uint16_t weights[4];
	};
	static_assert(sizeof(SkinWeight) == 16);

	/**
	* 離散 LOD 1 段ぶん(LOD1..)の区画(SkinnedMeshLod.md)。LOD0 は SkinnedMeshProduct の
	* root フィールド群が持つ(従来レイアウトのまま=LOD 無しアセットと同型)。
	* ZPRB は span 要素にネスト span を持てない(1 段 tail のみ)ため、可変長データ
	* (palette/subMeshes/meshletLods)は root の連結 span(lod*)へ置き、ここは offset/count のみ。
	* palette は **LOD ごと** — 影響 joint 集合が LOD で異なる。量子化 AABB は全 LOD 共通(root)。
	*/
	ZNSTRUCT(Product)
	struct SkinnedMeshLodProduct final
	{
		ZNPROPERTY(Field = 1)  uint32_t vertexCount{ 0 };
		ZNPROPERTY(Field = 2)  uint32_t indexCount{ 0 };
		ZNPROPERTY(Field = 3)  uint32_t meshletCount{ 0 };
		ZNPROPERTY(Field = 4)  uint32_t meshletVertexCount{ 0 };
		ZNPROPERTY(Field = 5)  uint32_t meshletTriangleCount{ 0 };
		ZNPROPERTY(Field = 6)  uint32_t meshletCullInfoCount{ 0 };
		//--- bulk チャンク添字(LOD0 の 0..6 に続く 7 本/LOD)---
		ZNPROPERTY(Field = 7)  uint32_t vertexChunk{ 0 };
		ZNPROPERTY(Field = 8)  uint32_t indexChunk{ 0 };
		ZNPROPERTY(Field = 9)  uint32_t meshletChunk{ 0 };
		ZNPROPERTY(Field = 10) uint32_t meshletVertexChunk{ 0 };
		ZNPROPERTY(Field = 11) uint32_t meshletTriangleChunk{ 0 };
		ZNPROPERTY(Field = 12) uint32_t meshletCullInfoChunk{ 0 };
		ZNPROPERTY(Field = 13) uint32_t skinWeightChunk{ 0 };
		//--- root 連結 span への区画(offset は要素単位。inverseBind は skinJoint×12 で暗黙)---
		ZNPROPERTY(Field = 14) uint32_t skinJointCount{ 0 };
		ZNPROPERTY(Field = 15) uint32_t skinJointOffset{ 0 };  // lodSkinJointPathHashes / lodJointBounds 内
		ZNPROPERTY(Field = 16) uint32_t subMeshCount{ 0 };
		ZNPROPERTY(Field = 17) uint32_t subMeshOffset{ 0 };    // lodSubMeshes 内
		ZNPROPERTY(Field = 18) uint32_t meshletLodCount{ 0 };
		ZNPROPERTY(Field = 19) uint32_t meshletLodOffset{ 0 }; // lodMeshletLods 内
		/** この LOD へ切り替える画面被覆率しきい値(被覆率がこれ**未満**でこの LOD 以降を使う)。 */
		ZNPROPERTY(Field = 20) float screenSize{ 0.0f };
	};

	/**
	* SkinnedMesh product。MeshProduct の全フィールド(Field 1..21 同一)+ SkinBinding。
	* MeshProduct と**別型・別 typeId**にする(静的メッシュの ProductVersion を昇版させない)。
	*/
	ZNSTRUCT(Product)
	struct SkinnedMeshProduct final
	{
		//--- MeshProduct と同一のフィールド群(Field 1..21)---
		ZNPROPERTY(Field = 1)  uint32_t vertexCount{ 0 };
		ZNPROPERTY(Field = 2)  uint32_t indexCount{ 0 };
		ZNPROPERTY(Field = 3)  uint32_t vertexStride{ 0 }; // sizeof(StaticMeshVertex)
		// Field 6..9 は旧 boundsMin/Max の成分散らし(tombstone)。
		ZNPROPERTY(Field = 4)  Vector3f boundsMin{};
		ZNPROPERTY(Field = 5)  Vector3f boundsMax{};
		ZNPROPERTY(Field = 10) ProductSpan<StaticMeshSubMesh> subMeshes{};
		ZNPROPERTY(Field = 11) ProductSpan<StaticMeshMeshletLod> meshletLods{};
		ZNPROPERTY(Field = 12) uint32_t meshletCount{ 0 };
		ZNPROPERTY(Field = 13) uint32_t meshletVertexCount{ 0 };
		ZNPROPERTY(Field = 14) uint32_t meshletTriangleCount{ 0 };
		ZNPROPERTY(Field = 15) uint32_t meshletCullInfoCount{ 0 };
		ZNPROPERTY(Field = 16) uint32_t vertexChunk{ 0 };
		ZNPROPERTY(Field = 17) uint32_t indexChunk{ 0 };
		ZNPROPERTY(Field = 18) uint32_t meshletChunk{ 0 };
		ZNPROPERTY(Field = 19) uint32_t meshletVertexChunk{ 0 };
		ZNPROPERTY(Field = 20) uint32_t meshletTriangleChunk{ 0 };
		ZNPROPERTY(Field = 21) uint32_t meshletCullInfoChunk{ 0 };

		//--- SkinBinding(inverse bind の所有はメッシュ側)---
		ZNPROPERTY(Field = 22) Guid skeletonGuid{};

		ZNPROPERTY(Field = 23) uint32_t skinJointCount{ 0 };

		/** このメッシュが参照する joint の pathHash 列(= palette の添字空間。頂点 index はここを指す)。 */
		ZNPROPERTY(Field = 24) ProductSpan<uint64_t> skinJointPathHashes{};

		/** inverse bind 行列(row-major 3x4 = 12 float × skinJointCount)。 */
		ZNPROPERTY(Field = 25) ProductSpan<float> inverseBind{};

		/**
		* skin joint ごとの「影響を持つ全頂点の、joint bind 位置からの**非加重**最大距離」。
		* 毎フレームのインスタンス境界 = union(jointPos ± jointBounds) の保守的合成に使う。
		*/
		ZNPROPERTY(Field = 26) ProductSpan<float> jointBounds{};

		/**
		* スキン済み頂点の量子化 AABB(メッシュローカル)。同ソースの全クリップをポーズ sweep した
		* 境界 ∪ バインド AABB+マージン。ランタイムはこれでスキン済みバッファのヘッダ(bias/step)を
		* 1 回だけ固定する(毎フレーム変更は velocity の格子が跳ぶため不可)。
		*/
		ZNPROPERTY(Field = 27) float quantBoundsMinX{ 0.0f };
		ZNPROPERTY(Field = 28) float quantBoundsMinY{ 0.0f };
		ZNPROPERTY(Field = 29) float quantBoundsMinZ{ 0.0f };
		ZNPROPERTY(Field = 30) float quantBoundsMaxX{ 0.0f };
		ZNPROPERTY(Field = 31) float quantBoundsMaxY{ 0.0f };
		ZNPROPERTY(Field = 32) float quantBoundsMaxZ{ 0.0f };

		/** スキンウェイト(SkinWeight 16B × vertexCount)の bulk チャンク。 */
		ZNPROPERTY(Field = 33) uint32_t skinWeightChunk{ 0 };

		/**
		* 将来: per-meshlet 影響ジョイント上位 N 本(meshlet 粒度カリング復活用。Nanite Skinned 型)。
		* v1 は 0 = 無し。
		*/
		ZNPROPERTY(Field = 34) uint32_t meshletInfluenceJointChunk{ 0 };

		/** slot 順の既定マテリアル(永続 Materials 順。index = StaticMeshSubMesh.materialSlot)。 */
		ZNPROPERTY(Field = 35) ProductSpan<Guid> defaultMaterials{};

		/**
		* 離散 LOD テーブル(LOD1.. のみ。root のフィールド群 = LOD0。SkinnedMeshLod.md)。
		* 空 = LOD なし(従来と同じ)。bulk チャンクは LOD0 の 7 本の後ろへ LOD ごとに 7 本ずつ続く。
		* 可変長データは下の連結 span(各エントリの offset/count が区画を指す)。
		*/
		ZNPROPERTY(Field = 36) ProductSpan<SkinnedMeshLodProduct> lods{};
		ZNPROPERTY(Field = 37) ProductSpan<uint64_t> lodSkinJointPathHashes{};
		ZNPROPERTY(Field = 38) ProductSpan<float> lodInverseBind{}; // 12 float × 各 LOD の skinJoint(連結)
		ZNPROPERTY(Field = 39) ProductSpan<float> lodJointBounds{};
		ZNPROPERTY(Field = 40) ProductSpan<StaticMeshSubMesh> lodSubMeshes{};
		ZNPROPERTY(Field = 41) ProductSpan<StaticMeshMeshletLod> lodMeshletLods{};
	};

	/** ルートモーション 1 フレーム(28B フラット。キャラ空間の絶対姿勢。デルタは差分で得る)。 */
	ZNSTRUCT(Product)
	struct AnimRootMotionKey final
	{
		ZNPROPERTY(Field = 1) float translationX{ 0.0f };
		ZNPROPERTY(Field = 2) float translationY{ 0.0f };
		ZNPROPERTY(Field = 3) float translationZ{ 0.0f };
		ZNPROPERTY(Field = 4) float rotationX{ 0.0f };
		ZNPROPERTY(Field = 5) float rotationY{ 0.0f };
		ZNPROPERTY(Field = 6) float rotationZ{ 0.0f };
		ZNPROPERTY(Field = 7) float rotationW{ 1.0f };
	};

	/**
	* ClipMarker 1 個(16B フラット。product span 要素かつ CPU 型として共用=AnimRootMotionKey と同じ流儀)。
	* 名前はランタイムに持たない(markerHash=FNV-1a 64。発火条件は AnimationModel.md §2-6)。
	* cook/合成側の契約: **time 昇順ソート済み**・time は [0, duration] 内。
	*/
	ZNSTRUCT(Product)
	struct AnimClipMarker final
	{
		ZNPROPERTY(Field = 1) uint64_t markerHash{ 0 }; // マーカー名の FNV-1a 64
		ZNPROPERTY(Field = 2) float time{ 0.0f };       // クリップ秒
		ZNPROPERTY(Field = 3) uint32_t _reserved{ 0 };  // 8B 整列(パディング決定性)
	};

	/**
	* AnimClip product。v1 = 固定レート(既定 30Hz)ベイク・非圧縮(圧縮は本 product の昇版で閉じる=
	* クリップは FBX から再 import 可能)。トラックは frame-major([frame][joint])= サンプル時に
	* 隣接 2 フレームの読みが連続。joint との結合は pathHash(index 直結にしない=骨格再 cook 耐性)。
	* ルートモーションは import 時に in-place 化済み(root の平面移動+ヨーは rootMotion 側へ分離され、
	* ポーズトラックの root からは除去されている)。
	*/
	ZNSTRUCT(Product)
	struct AnimClipProduct final
	{
		ZNPROPERTY(Field = 1) uint32_t jointCount{ 0 };  // トラック数
		ZNPROPERTY(Field = 2) uint32_t frameCount{ 0 };  // >= 1
		ZNPROPERTY(Field = 3) float frameRate{ 30.0f };
		ZNPROPERTY(Field = 4) float duration{ 0.0f };    // (frameCount-1)/frameRate

		ZNPROPERTY(Field = 5) ProductSpan<uint64_t> jointPathHashes{};

		/** ルートモーション(frameCount 個。空 = ルートモーション無しクリップ)。 */
		ZNPROPERTY(Field = 6) ProductSpan<AnimRootMotionKey> rootMotion{};

		ZNPROPERTY(Field = 7) float averageLinearVelocity{ 0.0f }; // m/s(rootMotion の事前計算)

		//--- bulk チャンク参照(frame-major)---
		ZNPROPERTY(Field = 8)  uint32_t rotationChunk{ 0 };    // float4(quat)× frame × joint
		ZNPROPERTY(Field = 9)  uint32_t translationChunk{ 0 }; // float3 × frame × joint
		ZNPROPERTY(Field = 10) uint32_t scaleChunk{ 0 };       // float(uniform)× frame × joint

		/** ClipMarker(time 昇順。空 = マーカー無し。旧 blob は field 欠落=空で読める)。 */
		ZNPROPERTY(Field = 11) ProductSpan<AnimClipMarker> markers{};
	};

	//==================================================================
	// CPU コンテナ(cook の入出力)
	//==================================================================

	/** ジョイント 1 個(CPU)。 */
	struct SkeletonJointData final
	{
		uint64_t pathHash{ 0 };
		int32_t parentIndex{ -1 };
		Vector3f bindTranslation{ 0.0f, 0.0f, 0.0f };
		Quaternion bindRotation{ 0.0f, 0.0f, 0.0f, 1.0f };
		Vector3f bindScale{ 1.0f, 1.0f, 1.0f };
		String name{}; // 表示用(canonical path ではなく leaf 名)
	};

	/** 骨格(親→子順ソート済みが不変量)。 */
	struct SkeletonData final
	{
		std::vector<SkeletonJointData> joints;
	};

	/** スキンメッシュ(RenderMeshData+SkinBinding)。weights は base.vertices と並列。 */
	struct SkinnedRenderMeshData final
	{
		RenderMeshData base;
		std::vector<SkinWeight> weights;
		Guid skeletonGuid{};
		std::vector<uint64_t> skinJointPathHashes;
		std::vector<float> inverseBind; // 12 float × skinJoint(row-major 3x4)
		std::vector<float> jointBounds; // skinJoint ごとの非加重最大距離
		Vector3f quantBoundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f quantBoundsMax{ 0.0f, 0.0f, 0.0f };

		/** 全フィールドへの非所有 view(GPU 化・読み専用消費はこちらを渡す)。 */
		[[nodiscard]] struct SkinnedRenderMeshView View() const noexcept;
	};

	/** SkinnedRenderMeshData と同形の非所有 view(RenderMeshView と同じ役割)。 */
	struct SkinnedRenderMeshView final
	{
		RenderMeshView base{};
		Span<const SkinWeight> weights{};
		Guid skeletonGuid{};
		Span<const uint64_t> skinJointPathHashes{};
		Span<const float> inverseBind{}; // 12 float × skinJoint(row-major 3x4)
		Span<const float> jointBounds{}; // skinJoint ごとの非加重最大距離
		Vector3f quantBoundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f quantBoundsMax{ 0.0f, 0.0f, 0.0f };
	};

	/** 読み込み済みの追加 LOD 1 段(view+切替しきい値。SkinnedMeshLod.md)。 */
	struct LoadedSkinnedMeshLod final
	{
		SkinnedRenderMeshView view{};
		float screenSize{ 0.0f }; // 画面被覆率がこれ未満でこの LOD 以降を使う
	};

	/**
	* ロード済み cooked スキンメッシュ(所有バイト+view。LoadedRenderMesh と同形)。
	* bulk = LOD0 の 7 本。追加 LOD(LOD1..)は lodBulk(7 本/LOD)+ lods(view)に載る。
	*/
	struct LoadedSkinnedRenderMesh final
	{
		ProductStorage payloadBlob; // 所有 = view の裏付け
		std::array<std::vector<std::byte>, 7> bulk{};
		SkinnedRenderMeshView view{};
		std::vector<std::vector<std::byte>> lodBulk{};  // 7 × lods.size()(所有)
		std::vector<LoadedSkinnedMeshLod> lods{};       // LOD1..(view は lodBulk/payloadBlob を指す)
	};

	/** アニメクリップ(CPU・frame-major)。 */
	struct AnimClipData final
	{
		float frameRate{ 30.0f };
		uint32_t frameCount{ 0 };
		float duration{ 0.0f };
		std::vector<uint64_t> jointPathHashes;
		std::vector<float> rotations;    // 4 × frame × joint(quat xyzw)
		std::vector<float> translations; // 3 × frame × joint
		std::vector<float> scales;       // 1 × frame × joint(uniform)
		std::vector<AnimRootMotionKey> rootMotion; // frameCount 個 or 空
		float averageLinearVelocity{ 0.0f };
		std::vector<AnimClipMarker> markers;       // time 昇順(ClipMarker。空=無し)
	};

	/**
	* point 1 個ぶんのオーサリング値ウェイト → 描画用 SkinWeight。
	* 上位 4 影響を選別し Σ=65535 に量子化する(丸め端数は最大ウェイトへ)。influenceCount==0 は
	* joint 0 全振り(「暗黙の bind 位置固定」を避ける)。同一 joint の重複は合算してから選ぶ。
	*/
	[[nodiscard]] SkinWeight QuantizeSkinWeight(const MeshPointSkinWeights& weights);

	/**
	* MeshDescriptor → スキンメッシュへ変換する(BuildRenderMesh のスキン版)。
	* 入力は **skin 込みの descriptor**(HasSkin() 必須。skin joint 列 + point ごとのウェイト)。
	*  - ウェイト: point ごとに QuantizeSkinWeight(上位 4・Σ=65535)。未設定 point は joint 0 全振り
	*    (Validate が MissingSkinWeight 警告を出す)
	*  - 溶接キーに **量子化済み SkinWeight を含める** — (pos,normal,uv) が同値でもウェイトが異なる
	*    point 由来の頂点は結合しない(結合すると誤ったスキニングになる)
	*  - SkinBinding: skinJointPathHashes / inverseBind は descriptor の skin joint 列をそのまま、
	*    jointBounds は「その joint に(選別前の)影響を持つ全 point の、joint バインドローカルでの
	*    非加重最大距離」を cook がここで計算する(bind スケールが 1 なら world 距離と一致。
	*    ポーズ側スケールはランタイム/sweep が乗せる)
	*  - skeletonGuid / quantBounds は呼び出し側が別途詰める(骨格アセット・クリップ sweep が必要)
	* 三角形化は MeshDescriptor::BuildTriangles()(earcut)= BuildRenderMesh と同じ正典三角形化。
	* 事前に PrepareMeshDescriptorForCook() を呼ぶこと。outIssues(非 null)には
	* 非単純 polygon(fan フォールバック)の警告を追記する。
	*/
	[[nodiscard]] SkinnedRenderMeshData BuildSkinnedRenderMesh(
		const MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues = nullptr);

	/**
	* SkinnedMesh のメッシュレット / LOD DAG を作る(BuildMeshlets(mesh.base, options) の入口)。頂点を動かす簡約
	* (MeshletBuildOptions::vertexUpdateFromLevel)は頂点を足してウェイトの並列配列(weights)と数が合わなくなるので、指定に依らず使わない。
	*/
	void BuildSkinnedMeshlets(SkinnedRenderMeshData& mesh, const MeshletBuildOptions& options);

	//--- .znasset 入出力(RenderMesh.h の Write/ReadMeshAssetFile と同じ流儀)---

	struct AssetFileHeader;

	[[nodiscard]] bool WriteSkeletonAssetFile(const char8_t* path, const Guid& assetGuid, const SkeletonData& skeleton);
	[[nodiscard]] bool ReadSkeletonAssetFile(const char8_t* path, SkeletonData& outSkeleton);
	/** 読み込み済み header+payload から読む(ランタイム経路=ファイル再オープン無し。bulk 無し=path 不要)。 */
	[[nodiscard]] bool ReadSkeletonAsset(
		const AssetFileHeader& header, Span<const std::byte> payload, SkeletonData& outSkeleton);

	/**
	* cooked SkinnedMesh を書く。additionalLods = 離散 LOD(LOD1..。SkinnedMeshLod.md)。
	* 切替しきい値(screenSize)は等比 0.5^i を自動設定する(LOD1=0.5, LOD2=0.25, ...)。
	*/
	[[nodiscard]] bool WriteSkinnedMeshAssetFile(const char8_t* path, const Guid& assetGuid,
		const SkinnedRenderMeshData& mesh,
		Span<const SkinnedRenderMeshData> additionalLods = Span<const SkinnedRenderMeshData>{});
	/** コピー読み(cook/テスト用)。**LOD0 のみ**(LOD 込みで読むなら LoadedSkinnedRenderMesh 版)。 */
	[[nodiscard]] bool ReadSkinnedMeshAssetFile(const char8_t* path, SkinnedRenderMeshData& outMesh);

	/** コピー無し読み(cook/テスト用の path 直読み)。ReadMeshAssetFile(LoadedRenderMesh&) と同じ契約。 */
	[[nodiscard]] bool ReadSkinnedMeshAssetFile(const char8_t* path, LoadedSkinnedRenderMesh& outMesh);
	/** 読み込み済み header+payload から読む(ランタイム経路。payload は所有権ごと move する)。 */
	[[nodiscard]] bool ReadSkinnedMeshAsset(
		const AssetFileHeader& header, ProductStorage&& payload, const char8_t* path,
		LoadedSkinnedRenderMesh& outMesh);

	[[nodiscard]] bool WriteAnimClipAssetFile(const char8_t* path, const Guid& assetGuid, const AnimClipData& clip);
	[[nodiscard]] bool ReadAnimClipAssetFile(const char8_t* path, AnimClipData& outClip);
	/** 読み込み済み header+payload から読む(ランタイム経路。bulk のみ path)。 */
	[[nodiscard]] bool ReadAnimClipAsset(
		const AssetFileHeader& header, Span<const std::byte> payload, const char8_t* path,
		AnimClipData& outClip);

	/** canonical joint path("a/b/c")の FNV-1a 64。cook/インポータ/ランタイムで共有する唯一のハッシュ。 */
	[[nodiscard]] uint64_t HashJointPath(std::u8string_view path);
}
