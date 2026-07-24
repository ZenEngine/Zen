#pragma once
#include <ZnMeshCook/RenderMesh.h>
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

	// アセット型 ID は ZnAsset/AssetTypeIds.h(単一真実。RenderMesh.h 経由で include 済み)。
	// kSkeletonAssetTypeId / kSkinnedMeshAssetTypeId / kAnimClipAssetTypeId。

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
		ZNPROPERTY(Field = 4)  float boundsMinX{ 0.0f };
		ZNPROPERTY(Field = 5)  float boundsMinY{ 0.0f };
		ZNPROPERTY(Field = 6)  float boundsMinZ{ 0.0f };
		ZNPROPERTY(Field = 7)  float boundsMaxX{ 0.0f };
		ZNPROPERTY(Field = 8)  float boundsMaxY{ 0.0f };
		ZNPROPERTY(Field = 9)  float boundsMaxZ{ 0.0f };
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

	/** ロード済み cooked スキンメッシュ(所有バイト+view。LoadedRenderMesh と同形・bulk は 7 本)。 */
	struct LoadedSkinnedRenderMesh final
	{
		std::vector<std::byte> payloadBlob;
		std::array<std::vector<std::byte>, 7> bulk{};
		SkinnedRenderMeshView view{};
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
	};

	/**
	* MeshDescriptor → スキンメッシュへ変換する(BuildRenderMesh のスキン版)。
	* pointWeights は MeshDescriptor の **point(control point)単位**の並列配列(skin-local index 済み)。
	* face-vertex の溶接キーに **正規化済み SkinWeight を含める** — (pos,normal,uv) が同値でも
	* ウェイトが異なる control point 由来の頂点は結合しない(結合すると誤ったスキニングになる)。
	* SkinBinding(pathHashes/inverseBind/jointBounds/quantBounds)は呼び出し側が別途詰める。
	*/
	[[nodiscard]] SkinnedRenderMeshData BuildSkinnedRenderMesh(
		const MeshDescriptor& mesh, Span<const SkinWeight> pointWeights);

	//--- .znasset 入出力(RenderMesh.h の Write/ReadMeshAssetFile と同じ流儀)---

	struct AssetFileHeader;

	[[nodiscard]] bool WriteSkeletonAssetFile(const char8_t* path, const Guid& assetGuid, const SkeletonData& skeleton);
	[[nodiscard]] bool ReadSkeletonAssetFile(const char8_t* path, SkeletonData& outSkeleton);
	/** 読み込み済み header+payload から読む(ランタイム経路=ファイル再オープン無し。bulk 無し=path 不要)。 */
	[[nodiscard]] bool ReadSkeletonAsset(
		const AssetFileHeader& header, Span<const std::byte> payload, SkeletonData& outSkeleton);

	[[nodiscard]] bool WriteSkinnedMeshAssetFile(const char8_t* path, const Guid& assetGuid, const SkinnedRenderMeshData& mesh);
	[[nodiscard]] bool ReadSkinnedMeshAssetFile(const char8_t* path, SkinnedRenderMeshData& outMesh);

	/** コピー無し読み(cook/テスト用の path 直読み)。ReadMeshAssetFile(LoadedRenderMesh&) と同じ契約。 */
	[[nodiscard]] bool ReadSkinnedMeshAssetFile(const char8_t* path, LoadedSkinnedRenderMesh& outMesh);
	/** 読み込み済み header+payload から読む(ランタイム経路。ReadMeshAsset と同じ契約=bulk のみ path)。 */
	[[nodiscard]] bool ReadSkinnedMeshAsset(
		const AssetFileHeader& header, Span<const std::byte> payload, const char8_t* path,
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
