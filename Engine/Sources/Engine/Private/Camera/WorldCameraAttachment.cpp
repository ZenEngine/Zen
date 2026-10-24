#include <ZnEngine/Camera/WorldCameraAttachment.h>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldCameraAttachment)
	ZEN_END_REFLECT(WorldCameraAttachment)

	WorldCameraAttachment::WorldCameraAttachment(World& world)
		: WorldSubsystem{ world }
	{
		_views.push_back(std::make_unique<CameraDirector>()); // メイン View(0)
	}

	WorldCameraAttachment::~WorldCameraAttachment() = default;

	CameraViewId WorldCameraAttachment::CreateView()
	{
		_views.push_back(std::make_unique<CameraDirector>());
		return static_cast<CameraViewId>(_views.size() - 1);
	}

	CameraDirector* WorldCameraAttachment::Director(const CameraViewId view) noexcept
	{
		return view < _views.size() ? _views[view].get() : nullptr;
	}

	const CameraDirector* WorldCameraAttachment::Director(const CameraViewId view) const noexcept
	{
		return view < _views.size() ? _views[view].get() : nullptr;
	}
}
