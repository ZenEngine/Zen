#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>   // ViewportContextRegistry = dod::slot_map<ViewportContext>(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/RenderScene.h>
#include <ZnEngine/Entity/World.h>
#include <memory>
#include <cstdint>

namespace zen
{
	class ShaderLibrary;
	class MeshFeature;
	class DeferredRenderer;
	class IViewportClient;
	class IEditorLink;
	class ResourceManager;
	class MaterialSystem;
	class SceneSyncWorldApplier;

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
		void SetEditorLink(IEditorLink* link);

		void PreInit();
		void Tick();

		/** UI・レンダラをデバイスより先に破棄する。ループ終了後に呼ぶこと。 */
		void Shutdown();

		[[nodiscard]] bool IsExitRequested() const;

	private:
		void ProcessEditorRuntimeMessages();
		void CollectAndUploadLights(); // World の LightComponent を集め DeferredRenderer へ毎フレーム供給

		uint64_t _frameCount{ 0 };
		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<ShaderLibrary> _shaderLibrary{};
		std::unique_ptr<MeshFeature> _meshFeature{};
		std::unique_ptr<DeferredRenderer> _deferred{}; // Deferred ライティング資源(PSO + dev ライト)
		std::unique_ptr<ResourceManager> _resourceManager{};      // アセットの所有/解決(EngineLoop が所有・参照を渡す)
		std::unique_ptr<MaterialSystem> _materialSystem{};  // 共有 GpuMaterial バッファの所有者
		std::unique_ptr<IViewportClient> _viewportClient{}; // 具象はアプリが注入(EngineLoop は基底のみ依存)
		ViewportClientList _clientList{};                   // 入力 fan-out + Update 駆動
		ViewportContextRegistry _viewports{};               // ViewportContext のレジストリ(注入=本クラス所有)
		RenderScene _scene{};                               // 描画対象(features)。ViewportContext から分離
		World _world{};                               // シーン(配置 Entity)。当面データのみ(描画配線は次段)
		std::unique_ptr<SceneSyncWorldApplier> _sceneSyncApplier{};
		IEditorLink* _editorLink{};
		ViewportId _mainViewportId{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
	};
}
