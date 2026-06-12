#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	/**
	* Dear ImGuiの描画バックエンド(自前RHI / bindless実装)。
	*
	* - 頂点・インデックスはフレームのトランジェントメモリに書き、頂点はByteAddressBufferの
	*   vertex pullingで読む(InputLayoutなし)。
	* - テクスチャはbindless SRVインデックスをそのままImTextureIDとして使う。
	*   エンジンのテクスチャをImGuiで表示したい場合は Device::GetSrvIndex(handle) を渡せばよい。
	* - 入力はimgui_impl_win32(WndProcはAppCore側で接続済み)。
	*/
	class ImGuiRenderer final
	{
	public:
		ImGuiRenderer(rhi::Device& device, void* windowHandle);
		~ImGuiRenderer();

		ImGuiRenderer(const ImGuiRenderer&) = delete;
		ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

		/** フレーム先頭で呼ぶ。以降ImGui::*でUIを構築できる。 */
		void NewFrame();

		/**
		* 構築したUIを描画する。RenderGraphのRasterパス(BeginRendering中)から呼ぶこと。
		* 内部でImGui::Render()を呼ぶ。
		*/
		void Render(rhi::CommandContext& commandContext);

	private:
		void CreateFontTexture();
		void CreatePipeline();

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::TextureHandle _fontTexture{};
	};
}
