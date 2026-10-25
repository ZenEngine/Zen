#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/CameraState.h>
#include <ZnCore/Math/Matrix44.h>
#include <cmath>
#include <limits>

namespace zen
{
	RenderView BuildRenderView(const CameraState& camera, uint32_t width, uint32_t height)
	{
		const float aspect{ height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f };
		RenderView view{};
		view.SetDimensions(width, height);
		const Matrix44f worldToView{ camera.ViewMatrix() };
		Matrix44f viewToClip{};
		if (camera.projection == CameraProjection::Orthographic)
		{
			// 正射影(有限 far の reverse-Z。深度は線形なので無限遠にできない)。
			// - farPlane>0(ゲームのカメラ = CameraComponent の奥行き): [nearPlane, farPlane] をそのまま使う。
			//   範囲が成り立たない値(far <= near・非有限)は最小の幅へ寄せる(行列を壊さない)。
			// - farPlane=0(エディタの従ビュー): 既定の大きな far で代用し、near は far と対称に負へ張り出す。
			//   軸固定ビューはカメラを注視点から有限距離に置くため、near をカメラ平面(正の値)にすると
			//   カメラ背後のジオメトリが視線の向きによって丸ごとクリップされる(反対側のビューでシーンが消える)。
			//   平行投影に前後の別は無いので、カメラ平面の背後も描く(DCC の従ビューと同じ挙動)。
			constexpr float kDefaultOrthoFar{ 1.0e5f };
			constexpr float kMinOrthoDepthRange{ 1.0e-3f };
			float nearPlane{ -kDefaultOrthoFar };
			float farPlane{ kDefaultOrthoFar };
			if (camera.farPlane > 0.0f)
			{
				nearPlane = std::isfinite(camera.nearPlane) ? camera.nearPlane : 0.0f;
				farPlane = std::isfinite(camera.farPlane) ? camera.farPlane : kDefaultOrthoFar;
				if (!(farPlane - nearPlane >= kMinOrthoDepthRange))
				{
					// 大きな near では +kMinOrthoDepthRange が丸めで消える(1e5 の ulp ≒ 0.008)ので、
					// 表せる次の値以上へ寄せて幅を必ず正にする。
					farPlane = std::fmax(nearPlane + kMinOrthoDepthRange,
						std::nextafter(nearPlane, std::numeric_limits<float>::infinity()));
				}
			}
			const float halfHeight{ camera.orthoHalfHeight > 1.0e-4f ? camera.orthoHalfHeight : 1.0e-4f };
			viewToClip = Matrix44f::OrthographicReverseRh(
				halfHeight * aspect, halfHeight, nearPlane, farPlane);
		}
		else
		{
			viewToClip = Matrix44f::PerspectiveInfiniteReverseRh(camera.fovYRadians, aspect, camera.nearPlane);
		}
		view.SetViewTransforms(worldToView, viewToClip); // worldToClip(=viewProj)を内部で合成
		// Clustered の froxel Z 分布・デカールの内外判定などの「カメラから near までの距離」。正射影の near は
		// 負(カメラ平面の背後)にもなるが、この値を距離として読む側のために 0 で止める。
		view.SetNearPlane(camera.nearPlane > 0.0f ? camera.nearPlane : 0.0f);
		return view;
	}
}
