#include <ZnRenderCore/RenderView.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/CameraState.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>

namespace zen
{
	RenderView BuildRenderView(const CameraState& camera, uint32_t width, uint32_t height)
	{
		const float aspect{ height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f };
		RenderView view{};
		view.SetDimensions(width, height);
		const Matrix44f worldToView{ camera.ViewMatrix() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(camera.fovYRadians, aspect, camera.nearPlane) };
		view.SetViewTransforms(worldToView, viewToClip); // worldToClip(=viewProj)を内部で合成
		view.SetNearPlane(camera.nearPlane); // Clustered の froxel Z 分布用
		return view;
	}
}
