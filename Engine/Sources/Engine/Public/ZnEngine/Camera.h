#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/MathUtility.h>

namespace zen
{
	/**
	* 単純なフライカメラ(位置 + yaw/pitch)。入力は持たず view 行列と投影パラメータを提供するだけ。
	* 右手系・reverse-Z(PerspectiveInfiniteReverseRh と整合)。シーン/ランタイム層(Engine)に属する。
	*/
	class Camera final
	{
	public:
		Vector3f position{ 0.0f, 0.0f, 3.0f };
		float yaw{ 0.0f };            // +Y 軸まわり(ラジアン)。0 で -Z を向く。
		float pitch{ 0.0f };          // 上下(ラジアン)。
		float fovYRadians{ 1.0472f }; // 60deg
		float nearPlane{ 0.1f };

		[[nodiscard]] Matrix44f ViewMatrix() const
		{
			const Quaternion rotation{ Quaternion::FromRotationY(yaw) * Quaternion::FromRotationX(pitch) };
			const Matrix44f world{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, rotation, position) };
			return world.InverseFast();
		}

		/** yaw に基づく水平前方(-Z 基準)。移動用。 */
		[[nodiscard]] Vector3f Forward() const
		{
			const auto [s, c] = Math::SinCos(yaw);
			return Vector3f{ -s, 0.0f, -c };
		}

		/** yaw に基づく右方向(+X 基準)。移動用。 */
		[[nodiscard]] Vector3f Right() const
		{
			const auto [s, c] = Math::SinCos(yaw);
			return Vector3f{ c, 0.0f, -s };
		}
	};
}
