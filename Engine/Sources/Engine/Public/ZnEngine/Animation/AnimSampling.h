#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <cstdint>
#include <vector>

namespace zen
{
	struct SkeletonData; // ZnMeshCook/SkinnedMesh.h
	struct AnimClipData;

	/** joint 1 個の local TRS(親空間。scale は uniform)。 */
	struct AnimTransform final
	{
		Vector3f translation{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
		float scale{ 1.0f };
	};

	/**
	* ポーズ(Esoterica 型: local=親空間が正、model はキャッシュ)。
	* local はスケルトンの joint 順(親→子)。ComposeModelPose が model(グローバル TRS)を埋める。
	*/
	struct AnimPose final
	{
		std::vector<AnimTransform> local;
		std::vector<AnimTransform> model; // ComposeModelPose 後に有効(それまでは空)
	};

	/** クリップ時間(整数フレーム+端数 [0,1))。ループ/クランプの正規化は SampleClip 側。 */
	struct AnimFrameTime final
	{
		uint32_t frame{ 0 };
		float alpha{ 0.0f };
	};

	/** 秒 → AnimFrameTime(loop=折り返し/非 loop=末端クランプ)。 */
	[[nodiscard]] ZNENGINE_API AnimFrameTime MakeFrameTime(const AnimClipData& clip, float timeSeconds, bool loop);

	/**
	* クリップ→スケルトンの joint remap(pathHash 結合)を作る。remap[clipJoint] = skeleton joint index
	* (見つからないトラックは -1 = 無視)。クリップ/スケルトン変更時に 1 回だけ呼んでキャッシュする。
	*/
	[[nodiscard]] ZNENGINE_API std::vector<int32_t> BuildClipRemap(const AnimClipData& clip, const SkeletonData& skeleton);

	/**
	* クリップをサンプルして local ポーズを書く(隣接 2 フレームの lerp/nlerp)。
	* トラックが無い joint は bind local(スケルトンの参照ポーズ)のまま。
	* outPose.local はスケルトン joint 数へリサイズされる(model はクリアされる)。
	*/
	ZNENGINE_API void SampleClip(const AnimClipData& clip, const SkeletonData& skeleton,
		const std::vector<int32_t>& remap, AnimFrameTime time, AnimPose& outPose);

	/** bind local(参照ポーズ)を書く(クリップ無し時のフォールバック)。 */
	ZNENGINE_API void SampleBindPose(const SkeletonData& skeleton, AnimPose& outPose);

	/** local → model(親→子 1 パス合成。スケルトンは親→子順ソート済みが前提)。 */
	ZNENGINE_API void ComposeModelPose(const SkeletonData& skeleton, AnimPose& pose);

	/**
	* firstJoint 以降の joint だけ local → model を合成し直す(firstJoint より前の model は不変として使う)。
	* 1 joint の local を書き換えた後に、その joint と子孫を更新する用(子孫は親より後ろ = スケルトンの不変量)。
	* model は合成済み(joint 数ぶんある)であること。
	*/
	ZNENGINE_API void ComposeModelPoseFrom(const SkeletonData& skeleton, AnimPose& pose, size_t firstJoint);

	/**
	* 2 ポーズの local ブレンド(純関数)。translation/scale=lerp、rotation=nlerp(最短経路+正規化)。
	* alpha=0 → a / alpha=1 → b。a と b は同 joint 数であること。outPose は a/b と同一でもよい
	* (in-place 可)。outPose.model はクリアされる(必要なら ComposeModelPose を呼び直す)。
	*/
	ZNENGINE_API void BlendPoses(const AnimPose& a, const AnimPose& b, float alpha, AnimPose& outPose);

	/**
	* model TRS → row-major 3x4 行列(12 float)。palette = これ ∘ inverseBind。
	*/
	ZNENGINE_API void ModelTransformToMatrix3x4(const AnimTransform& model, float out12[12]);

	/** row-major 3x4 の合成 out = a ∘ b(out·v = a·(b·v))。palette 構築用。 */
	ZNENGINE_API void MulMatrix3x4(const float a[12], const float b[12], float out12[12]);
}
