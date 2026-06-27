#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnEngine/ViewportId.h> // ViewportId / ViewportContextRegistry(描画対象を id で解決)
#include <unordered_map>
#include <memory>

namespace zen
{
	class UiWindow;
	class RenderGraphResourcePool;
	class RenderGraphProfiler;
	class ImGuiRenderer;
	class ConsoleWindow;
	class ViewportContext;
	class ShaderLibrary;

	class ZNUI_API UiRenderer final : public IWindowEventListener
	{
	public:
		explicit UiRenderer(rhi::Device* device);
		~UiRenderer() override;

		void CreateViewport(UiWindow& window);
		void DrawWindows(UiWindow* window);

		/**
		* 描画するビューポートを設定する(所有しない)。コンポーザは毎フレーム、その Viewport を
		* オフスクリーンへ描かせ(`Viewport::Render`)、backbuffer へ合成して ImGui を重ねる。
		* シーン(features/カメラ)は Viewport 側が持つ(UI は scene を所有しない)。
		*/
		void SetViewport(ViewportContextRegistry* registry, ViewportId id)
		{
			_viewportRegistry = registry;
			_viewportId = id;
		}

		/** 合成 PSO 生成に使うシェーダライブラリを与える(所有しない)。上位が起動時に設定。 */
		void SetShaderLibrary(ShaderLibrary* shaders) { _shaders = shaders; }

		//--- 入力は受け取らない(IWindowEventListenerのうちレンダラの関心はリサイズのみ)。
		//    キーバインドやImGui IOへの転送は InputRouter / ImGuiInputBackend が担当する。

		/** ウィンドウのリサイズにスワップチェーンを追従させる。 */
		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;

	private:
		void DrawWindow_RenderThread(rhi::SwapChain* swapChain);
		void EnsureCompositePipeline();
		std::unordered_map<UiWindow*, std::unique_ptr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
		std::unique_ptr<RenderGraphResourcePool> _resourcePool{};
		std::unique_ptr<RenderGraphProfiler> _profiler{};
		std::unique_ptr<ImGuiRenderer> _imgui{};
		std::unique_ptr<ConsoleWindow> _console{};
		ViewportContextRegistry* _viewportRegistry{ nullptr }; // 描画対象の解決元(所有しない)
		ViewportId _viewportId{};                              // 描画する viewport(毎フレーム registry で解決=stale 回避)
		ShaderLibrary* _shaders{ nullptr };       // 合成 PSO 用(所有しない)
		rhi::PipelineHandle _compositePipeline{}; // オフスクリーン→backbuffer の合成 PSO(遅延生成)
	};
}
