#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>

namespace zen
{
	/**
	* 描画に使う「視点状態」(位置 + 回転 + レンズ)。純データ。ViewportClient が所有し、入力で更新する。
	* RenderView(viewProj)は毎フレーム BuildRenderView がこれ + ビューポート寸法から合成する。
	* 右手系・reverse-Z 前提(farPlane=0 は無限遠 reverse-Z)。
	*/
	struct CameraState final
	{
		Vector3f position{ 0.0f, 0.0f, 3.0f };
		Quaternion rotation{ Quaternion::Identity }; // identity で -Z を向く
		float fovYRadians{ 1.0472f };                // 60deg
		float nearPlane{ 0.1f };
		float farPlane{ 0.0f };                      // 0 = 無限遠(reverse-Z)

		[[nodiscard]] Matrix44f ViewMatrix() const
		{
			const Matrix44f world{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, rotation, position) };
			return world.InverseFast();
		}

		[[nodiscard]] Vector3f Forward() const { return rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }); }
		[[nodiscard]] Vector3f Right() const { return rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }); }
		[[nodiscard]] Vector3f Up() const { return rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }); }
	};
}
