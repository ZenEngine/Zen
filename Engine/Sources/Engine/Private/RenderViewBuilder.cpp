#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/CameraState.h>
#include <ZnCore/Math/Matrix44.h>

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
			// 正射影(有限 far の reverse-Z)。farPlane=0(無限遠指定)は既定の大きな far で代用する。
			constexpr float kDefaultOrthoFar{ 1.0e5f };
			const float farPlane{ camera.farPlane > 0.0f ? camera.farPlane : kDefaultOrthoFar };
			const float halfHeight{ camera.orthoHalfHeight > 1.0e-4f ? camera.orthoHalfHeight : 1.0e-4f };
			viewToClip = Matrix44f::OrthographicReverseRh(
				halfHeight * aspect, halfHeight, camera.nearPlane, farPlane);
		}
		else
		{
			viewToClip = Matrix44f::PerspectiveInfiniteReverseRh(camera.fovYRadians, aspect, camera.nearPlane);
		}
		view.SetViewTransforms(worldToView, viewToClip); // worldToClip(=viewProj)を内部で合成
		view.SetNearPlane(camera.nearPlane); // Clustered の froxel Z 分布用
		return view;
	}
}
