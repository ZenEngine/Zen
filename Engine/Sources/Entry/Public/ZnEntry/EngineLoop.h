#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>   // ViewportContextRegistry = dod::slot_map<ViewportContext>(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/RenderScene.h>
#include <memory>
#include <cstdint>

namespace zen
{
	class ShaderLibrary;
	class MeshFeature;
	class IViewportClient;

	class EngineLoop final
	{
	public:
		EngineLoop() = default;
		~EngineLoop();

		/**
		* ビューポートの視点/入力を司る client を注入する(PreInit より前に呼ぶ)。具象
		* (例: EditorViewportClient)は合成ルート=アプリ側が生成する。EngineLoop は基底のみ知る。
		*/
		void SetViewportClient(std::unique_ptr<IViewportClient> client);

		void PreInit();
		void Tick();

		/** UI・レンダラをデバイスより先に破棄する。ループ終了後に呼ぶこと。 */
		void Shutdown();

		[[nodiscard]] bool IsExitRequested() const;

	private:
		uint64_t _frameCount{ 0 };
		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<ShaderLibrary> _shaderLibrary{};
		std::unique_ptr<MeshFeature> _meshFeature{};
		std::unique_ptr<IViewportClient> _viewportClient{}; // 具象はアプリが注入(EngineLoop は基底のみ依存)
		ViewportClientList _clientList{};                   // 入力 fan-out + Update 駆動
		ViewportContextRegistry _viewports{};               // ViewportContext のレジストリ(注入=本クラス所有)
		RenderScene _scene{};                               // 描画対象(features)。ViewportContext から分離
		ViewportId _mainViewportId{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
	};
}
