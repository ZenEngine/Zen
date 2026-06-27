#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnCore/Math/Matrix44.h>
#include <unordered_map>
#include <memory>
#include <vector>

namespace zen
{
	class UiWindow;
	class RenderGraphResourcePool;
	class RenderGraphProfiler;
	class ImGuiRenderer;
	class ConsoleWindow;
	class IRenderFeature;

	class ZNUI_API UiRenderer final : public IWindowEventListener
	{
	public:
		explicit UiRenderer(rhi::Device* device);
		~UiRenderer() override;

		void CreateViewport(UiWindow& window);
		void DrawWindows(UiWindow* window);

		/**
		* フレームの scene パスを寄与するレンダー機能を登録する(UI パスより前に実行される)。
		* コンポーザ(本クラス)は backbuffer のクリア後、登録順に各 feature の AddPasses を呼び、
		* 最後に ImGui を重ねる。所有はしない(呼び出し側が寿命を管理)。
		*/
		void AddFeature(IRenderFeature* feature);

		/**
		* 現在のビュー(カメラ)を設定する。上位(Engine/EngineLoop)が毎フレーム呼ぶ。
		* 投影はコンポーザがバックバッファの aspect 込みで合成し、各 feature の RenderFeatureView へ渡す。
		*/
		void SetView(const Matrix44f& view, float fovYRadians, float nearPlane);

		//--- 入力は受け取らない(IWindowEventListenerのうちレンダラの関心はリサイズのみ)。
		//    キーバインドやImGui IOへの転送は InputRouter / ImGuiInputBackend が担当する。

		/** ウィンドウのリサイズにスワップチェーンを追従させる。 */
		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;

	private:
		void DrawWindow_RenderThread(rhi::SwapChain* swapChain);
		std::unordered_map<UiWindow*, std::unique_ptr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
		std::unique_ptr<RenderGraphResourcePool> _resourcePool{};
		std::unique_ptr<RenderGraphProfiler> _profiler{};
		std::unique_ptr<ImGuiRenderer> _imgui{};
		std::unique_ptr<ConsoleWindow> _console{};
		std::vector<IRenderFeature*> _features{};
		Matrix44f _view{ Matrix44f::Identity };
		float _viewFovYRadians{ 1.0472f };
		float _viewNearPlane{ 0.1f };
	};
}
