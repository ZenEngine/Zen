#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <memory>
#include <cstdint>

namespace zen
{
	class ShaderLibrary;
	class MeshFeature;
	class Camera;
	class CameraController;

	class EngineLoop final
	{
	public:
		EngineLoop() = default;
		~EngineLoop();

		void PreInit();
		void Tick();

		/** UI・レンダラをデバイスより先に破棄する。ループ終了後に呼ぶこと。 */
		void Shutdown();

		[[nodiscard]] bool IsExitRequested() const;

	private:
		uint64_t _frameCount{ 0 };
		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<ShaderLibrary> _shaderLibrary{};
		std::unique_ptr<Camera> _camera{};
		std::unique_ptr<CameraController> _cameraController{};
		std::unique_ptr<MeshFeature> _meshFeature{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
	};
}
