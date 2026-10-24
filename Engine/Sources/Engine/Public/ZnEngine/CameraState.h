#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>

namespace zen
{
	/** 投影の種類。Orthographic は編集用の従ビュー(Top/Front/Side 等)向け。 */
	enum class CameraProjection : uint8_t
	{
		Perspective,
		Orthographic,
	};

	/**
	* 描画に使う「視点状態」(位置 + 回転 + レンズ)。純データ。ViewportClient が所有し、入力で更新する。
	* RenderView(viewProj)は毎フレーム BuildRenderView がこれ + ビューポート寸法から合成する。
	* 右手系・reverse-Z 前提(透視は farPlane=0 で無限遠 reverse-Z。正射影は有限 far の reverse-Z)。
	* 注意: 正射影はジオメトリ描画/ピック/選択は正しいが、透視前提のパス(SSAO/SSR/クラスタ
	* ローカルライト/雲/グリッドのレイ復元等)は正しくない=編集用の従ビュー向け。
	*/
	struct CameraState final
	{
		Vector3f position{ 0.0f, 0.0f, 3.0f };
		Quaternion rotation{ Quaternion::Identity }; // identity で -Z を向く
		float fovYRadians{ 1.0472f };                // 60deg
		float nearPlane{ 0.1f };
		float farPlane{ 0.0f };                      // 0 = 無限遠(reverse-Z。正射影では既定 far を使う)
		CameraProjection projection{ CameraProjection::Perspective };
		float orthoHalfHeight{ 10.0f };              // 正射影の画面半高(ワールド単位。ズーム=これを増減)
		/**
		* この視点の出どころの Entity(EntityHandle raw。0 = Entity なし = エディタのフリーカメラ等)。
		* ポストプロセスの「カメラ層」(そのカメラ Entity に付けた Effect)をどの view に効かせるかの判定にだけ使う。
		* 投影・位置はこの値に依存しない(Docs/Design/PostProcessRegistry.md §6)。
		*/
		uint64_t sourceEntityRaw{ 0 };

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
