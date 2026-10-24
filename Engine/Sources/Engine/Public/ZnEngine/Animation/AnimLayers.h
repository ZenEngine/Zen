#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnCore/Containers/Span.h>
#include <array>
#include <cstdint>
#include <vector>

namespace zen
{
	struct SkeletonData; // ZnMeshCook/SkinnedMesh.h

	/*
	* アニメーションのレイヤー(Docs/Design/AnimationLayersIk.md §2-4)。ベースのポーズの上に slot 1..kMaxAnimLayers の
	* 再生を順に重ねる。ここは**純関数**だけ(マスクの重みの構築・1 レイヤーの合成)。再生の状態とハンドルは
	* WorldAnimationAttachment が持つ。
	*/

	/** レイヤーの slot 数(0 はベース。レイヤーは 1..kMaxAnimLayers)。 */
	inline constexpr uint32_t kMaxAnimLayers{ 3 };

	/** マスクのエントリの上限。 */
	inline constexpr uint32_t kMaxAnimBoneMaskEntries{ 8 };

	/** レイヤーの重ね方。 */
	enum class AnimLayerMode : uint8_t
	{
		Override, // ベースとレイヤーを重み(× マスク)で混ぜる(local)
		Additive, // レイヤーの「参照ポーズとの差分」を重み(× マスク)だけベースへ足す
	};

	/** マスクのエントリ 1 件。joint の重み = 自分か、いちばん近い祖先のエントリの重み。 */
	struct AnimBoneMaskEntry final
	{
		uint64_t jointPathHash{ 0 }; // HashJointPath(スケルトンの joint のパス)
		float weight{ 1.0f };
	};

	/**
	* レイヤーの再生要求(Controller の PlayLayer。§2-4)。play の意味(再生源・loop・rate・priority・startTime)は
	* ベースの Play と同じで、priority は slot の中だけで比べる。play.fade は slot の遷移(snapshot からのフェード、
	* 空の slot なら重みの立ち上がり)の秒数。Additive の再生源はクリップだけ。
	*/
	struct AnimLayerRequest final
	{
		uint32_t layer{ 1 }; // 1..kMaxAnimLayers
		AnimPlayRequest play{};
		AnimLayerMode mode{ AnimLayerMode::Override };
		float weight{ 1.0f }; // 0..1
		std::array<AnimBoneMaskEntry, kMaxAnimBoneMaskEntries> mask{};
		uint32_t maskCount{ 0 }; // 0 = 全身
	};

	/**
	* マスクの joint ごとの重みを作る(純関数)。joint の重み = 自分か、いちばん近い祖先のエントリの重み(0..1 に収める)。
	* どのエントリの下にも無い joint は 0。**エントリ 0 個 = 全身 1**。スケルトンに無い joint のエントリは無視し、
	* その数を outUnknownEntries に返す(呼び出し側が warning を出す = 黙って全身にしない)。
	* 同じ joint のエントリが複数あれば後のものが勝つ。outWeights は joint 数へリサイズする。
	*/
	ZNENGINE_API void BuildBoneMaskWeights(const SkeletonData& skeleton, Span<const AnimBoneMaskEntry> entries,
		std::vector<float>& outWeights, uint32_t& outUnknownEntries);

	/**
	* 1 レイヤーをベースへ重ねる(純関数・local のみ。model はクリアする)。
	*  - Override: base = blend(base, layer, weight × mask[j])(平行移動・スケールは lerp、回転は最短の nlerp)。
	*  - Additive: base へ「layer − reference」を weight × mask[j] だけ足す
	*    (t += (t_l − t_ref)·w、r = nlerp(I, r_l·r_ref⁻¹, w)·r、s *= lerp(1, s_l / s_ref, w))。reference は必須。
	* layer / reference / mask / base の joint 数は同じであること。weight は 0..1 に収める。
	*/
	ZNENGINE_API void ApplyAnimLayer(const AnimPose& layer, const AnimPose* reference, Span<const float> mask,
		AnimLayerMode mode, float weight, AnimPose& inOutBase);

	/**
	* slot の遷移の合成(§2-4。純関数・local のみ): affected[j] が立っている joint だけ inOut を snapshot へ
	* snapshotWeight だけ寄せる(out = blend(inOut, snapshot, snapshotWeight))。snapshotWeight = 1 − 経過。
	* snapshot / affected / inOut の joint 数は同じであること。model はクリアする。
	*/
	ZNENGINE_API void BlendLayerSnapshot(const AnimPose& snapshot, Span<const uint8_t> affected, float snapshotWeight,
		AnimPose& inOut);
}
