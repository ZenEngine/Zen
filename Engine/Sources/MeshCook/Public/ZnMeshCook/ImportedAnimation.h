#pragma once
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	//==================================================================
	// ImportedAnimation — Skeleton / AnimClip の **authoring 形式**(versioned バイナリ codec)。
	//
	// 役割: ImportedMeshGeometry(ZMGI)と同じく、Fbx2Asset(生成者)⇄ C# importer(最終 .znasset の
	// 所有者)間の一時輸送物、および source .znasset の bulk[0](不透明 blob)としての永続形。
	// **ZPRB(runtime product)ではない** — source/product の境界を保つため自前の magic/version で
	// 自己検証する。cook(MeshCookHost)がここから SkeletonProduct / AnimClipProduct を生成する。
	//
	// AnimClip は「一定レートで再サンプルした非圧縮」(UE/Unity と同じ結論。FBX のカーブ表現は SDK の
	// 外で忠実に再評価できない): joint ごとの local TRS を float32 でソースのレートで全フレーム保持し、
	// ルートモーションは**抽出しない**(root のトラックを生のまま持つ。抽出は cook 設定)。
	// スケールは per-axis のまま持つ(product は uniform に縮退。将来 product 側で非一様対応しても再 import 不要)。
	// この並び(一様サンプル・float32 qvv・親付き階層+参照ポーズ)は ACL の入力形そのもの=
	// 圧縮を cook に足すときに authoring 側は変わらない。
	//
	// レイアウト(little-endian・全 POD memcpy):
	//   'ZSKA' v1: [magic u32][version u16 = 1][reserved u16][jointCount u32][namesByteCount u32]
	//              joints : ImportedSkeletonJoint × jointCount(56B。親→子順ソート済み)
	//              names  : UTF-8 × namesByteCount('\n' 連結。表示用 leaf 名)
	//   'ZANA' v1: [magic u32][version u16 = 1][reserved u16][jointCount u32][frameCount u32]
	//              [sampleRate f32][rootJoint u32(0xFFFFFFFF = 無し)]
	//              jointPathHashes : u64 × jointCount
	//              rotations       : f32 × 4 × frameCount × jointCount(quat xyzw・frame-major)
	//              translations    : f32 × 3 × frameCount × jointCount(m)
	//              scales          : f32 × 3 × frameCount × jointCount(per-axis)
	// 読みは magic/version/サイズ整合を全検証(不正 = false・fail-loud)。
	//==================================================================

	inline constexpr uint32_t kImportedSkeletonMagic{ 0x414B535Au };  // 'ZSKA'(LE で "ZSKA")
	inline constexpr uint16_t kImportedSkeletonVersion{ 1 };
	inline constexpr uint32_t kImportedAnimClipMagic{ 0x414E415Au };  // 'ZANA'(LE で "ZANA")
	inline constexpr uint16_t kImportedAnimClipVersion{ 1 };
	inline constexpr uint32_t kImportedAnimClipNoRootJoint{ 0xFFFFFFFFu };

	/** joint 1 個(codec 要素・56B フラット。SkeletonJointProduct と同じ並びだが別物=source 側の宣言)。 */
	struct ImportedSkeletonJoint final
	{
		uint64_t pathHash{ 0 };
		int32_t parentIndex{ -1 };
		uint32_t reserved{ 0 };
		float translation[3]{ 0.0f, 0.0f, 0.0f };
		float rotation[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
		float scale[3]{ 1.0f, 1.0f, 1.0f };
	};
	static_assert(sizeof(ImportedSkeletonJoint) == 56);

	/** アニメクリップの authoring 形(CPU・frame-major・生トラック)。 */
	struct ImportedAnimClipData final
	{
		float sampleRate{ 30.0f };
		uint32_t frameCount{ 0 };
		uint32_t rootJoint{ kImportedAnimClipNoRootJoint }; // ルートモーション抽出の対象(jointPathHashes の添字)
		std::vector<uint64_t> jointPathHashes;
		std::vector<float> rotations;    // 4 × frame × joint(quat xyzw)
		std::vector<float> translations; // 3 × frame × joint
		std::vector<float> scales;       // 3 × frame × joint(per-axis)

		[[nodiscard]] size_t SampleCount() const noexcept
		{
			return static_cast<size_t>(frameCount) * jointPathHashes.size();
		}
	};

	//--- Skeleton ---
	[[nodiscard]] std::vector<std::byte> BuildImportedSkeleton(const SkeletonData& skeleton);
	[[nodiscard]] bool ParseImportedSkeleton(Span<const std::byte> blob, SkeletonData& outSkeleton);
	/** source .znasset(typeId = AssetTypeIds::kSkeleton)の bulk[0] から読む(payload=C# ZTFS は触らない)。 */
	[[nodiscard]] bool ReadImportedSkeletonFromAsset(const char8_t* path, SkeletonData& outSkeleton);

	//--- AnimClip ---
	[[nodiscard]] std::vector<std::byte> BuildImportedAnimClip(const ImportedAnimClipData& clip);
	[[nodiscard]] bool ParseImportedAnimClip(Span<const std::byte> blob, ImportedAnimClipData& outClip);
	/** source .znasset(typeId = AssetTypeIds::kAnimClip)の bulk[0] から読む。 */
	[[nodiscard]] bool ReadImportedAnimClipFromAsset(const char8_t* path, ImportedAnimClipData& outClip);

	/** AnimClip の cook 設定(C# AnimClipAsset の cook プロパティが真実。ここは値の受け皿)。 */
	struct AnimClipCookOptions final
	{
		/**
		* ルートモーション in-place 化: rootJoint の水平移動+ヨーを rootMotion 側へ分離し、
		* ポーズ側 root からは除去する(水平移動 1cm / ヨー ~0.5° 未満のクリップは rootMotion 空)。
		*/
		bool extractRootMotion{ true };
	};

	/**
	* authoring 形 → product 形(CPU)。スケールは per-axis 平均で uniform に縮退、duration を確定、
	* 設定に応じてルートモーションを抽出する。markers は付けない(呼び出し側が編集データから足す)。
	*/
	void CookAnimClip(const ImportedAnimClipData& clip, const AnimClipCookOptions& options, AnimClipData& outClip);

	/** ルートモーション in-place 化(CookAnimClip の部品。rootJoint 無し/移動無しは何もせず false)。 */
	bool ExtractRootMotionInPlace(AnimClipData& clip, uint32_t rootJoint);

	/**
	* 旧形式(product 直置きの .znasset が source を兼ねていた時代)からの移行: product 形 → authoring 形。
	* 抽出済みルートモーションは root トラックへ戻す(抽出の逆操作)。scales は uniform を 3 軸へ複製。
	* rootJoint は rootMotion があれば 0(cook は親→子順に並べるので root は先頭)、無ければ「無し」。
	*/
	[[nodiscard]] ImportedAnimClipData ImportedAnimClipFromCooked(const AnimClipData& cooked);
}
