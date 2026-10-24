#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/CameraState.h>
#include <cstdint>

namespace zen
{
	/** ブレンド曲線(alpha 0→1 の写像。端点一致・単調・overshoot 無し)。 */
	enum class CameraBlendCurve : uint8_t
	{
		Linear,
		SmoothStep,
		EaseIn,  // ゆっくり出て速く着く(二次)
		EaseOut, // 速く出てゆっくり着く(二次)
	};

	/**
	* 視点の切替を「どう繋ぐか」の指定(CameraDirector の SetTarget/ClearTarget/SetOverride に添える)。
	* durationSeconds<=0 は Cut(不連続=履歴リセット)。負/NaN も Cut として扱う。
	*/
	struct CameraTransitionSpec final
	{
		float durationSeconds{ 0.0f };
		CameraBlendCurve curve{ CameraBlendCurve::SmoothStep };

		[[nodiscard]] static constexpr CameraTransitionSpec Cut() noexcept { return CameraTransitionSpec{}; }
		[[nodiscard]] static constexpr CameraTransitionSpec Blend(
			const float seconds, const CameraBlendCurve blendCurve = CameraBlendCurve::SmoothStep) noexcept
		{
			return CameraTransitionSpec{ seconds, blendCurve };
		}
		[[nodiscard]] bool IsCut() const noexcept { return !(durationSeconds > 0.0f); } // NaN も Cut
	};

	/** 曲線を評価する(t は 0..1 にクランプ)。 */
	[[nodiscard]] ZNENGINE_API float EvaluateCameraBlendCurve(CameraBlendCurve curve, float t) noexcept;

	/**
	* 2 つの視点状態を alpha(0=from / 1=to)で合成する純関数。
	* 位置は線形、回転は正規化四元数の最短経路(nlerp)、fovY/正射影半高は線形。
	* 投影種別・near/far・sourceEntityRaw は「入側(to)」の値(離散値は補間しない)。
	*/
	[[nodiscard]] ZNENGINE_API CameraState BlendCameraStates(const CameraState& from, const CameraState& to, float alpha) noexcept;
}
