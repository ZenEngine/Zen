#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/CameraState.h>
#include <ZnCore/Math/Matrix44.h>

namespace zen
{
	RenderView BuildRenderView(const CameraState& camera, uint32_t width, uint32_t height)
	{
		const float aspect{ height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f };
		RenderView view{};
		view.width = width;
		view.height = height;
		view.viewProj =
			Matrix44f::PerspectiveInfiniteReverseRh(camera.fovYRadians, aspect, camera.nearPlane) * camera.ViewMatrix();
		return view;
	}
}
