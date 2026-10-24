#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	/**
	* スキンメッシュ描画へのポーズ供給契約(binder が毎フレーム引く生 float API)。
	* 正実装は WorldAnimationAttachment(World のアニメ評価)。エディタのアニメプレビューは
	* World を介さず自前サンプルのポーズを供給する — binder(RenderSceneBinder::UpdateSkinnedFrames)
	* はこの契約しか見ない。
	*/
	class ZNENGINE_API ISkinnedPoseSource
	{
	public:
		virtual ~ISkinnedPoseSource() = default;

		/**
		* skin palette(row-major 3x4 × skinJoint 数)を out12PerJoint(12×N float)へ書く。
		* palette = model(pathHash で引いた joint)∘ inverseBind。評価済みポーズが無ければ false
		* (binder は identity のまま=変形なし)。
		*/
		[[nodiscard]] virtual bool BuildPalette(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> inverseBind12,
			float* out12PerJoint) const = 0;

		/**
		* swept 境界(前∪現ポーズの jointPos ± jointBounds の合成球)。呼び側は dst 量子化窓(clamp 境界)にも
		* 使うので、**返す境界は skinJoint 全頂点の描画位置を包む**こと(結合できない joint = identity 出力が
		* あるなら false)。false = ポーズ無し/部分一致(呼び側は cook の量子化 AABB へフォールバック)。
		*/
		[[nodiscard]] virtual bool BuildSweptBounds(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> jointBounds,
			Vector3f& outCenter, float& outRadius) const = 0;
	};
}
