#pragma once

#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnUiCore/Paint/UiDrawList.h>

namespace zen
{
	class ImGuiRenderer;

	/**
	* UiDrawList(ZnUiCore)を bindless vertex pulling で描く(ImGuiRenderer と同形の経路)。
	*
	* - 頂点・インデックスは毎フレーム、フレームのトランジェントメモリへコピーする
	*   (DrawList 自体は dirty フレームのみ再記録され、無変化フレームは前回内容を再アップロード)。
	* - テクスチャ id の解決(UiCore の不透明 id → bindless SRV)は描画時に行う
	*   (フォント atlas は成長で SRV が変わり得るため、shaping 時に固定しない)。
	* - RenderGraph の raster パス内(BeginRendering 中)から Render を呼ぶ契約。
	*/
	class UiBatchRenderer final
	{
	public:
		UiBatchRenderer(rhi::Device& device, ImGuiRenderer& imgui);
		~UiBatchRenderer();

		UiBatchRenderer(const UiBatchRenderer&) = delete;
		UiBatchRenderer& operator=(const UiBatchRenderer&) = delete;

		void Render(
			rhi::CommandContext& commandContext, const ui::UiDrawList& drawList,
			uint32_t framebufferWidth, uint32_t framebufferHeight);

	private:
		void CreatePipeline();
		[[nodiscard]] static uint32_t ResolveTexture(uint32_t texture);

		rhi::Device& _device;
		ImGuiRenderer& _imgui;	// フォントatlas更新(テクスチャ要求処理)の共有先
		rhi::PipelineHandle _pipeline{};
	};
}
