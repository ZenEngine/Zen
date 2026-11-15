#pragma once

#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnUiCore/Paint/UiDrawList.h>

namespace zen
{
	class ImGuiRenderer;
	class UiFontAtlasUploader;

	/**
	* UiDrawList(ZnUiCore)を bindless vertex pulling で描く(ImGuiRenderer と同形の経路)。
	*
	* - 頂点・インデックスは毎フレーム、フレームのトランジェントメモリへコピーする
	*   (DrawList 自体は dirty フレームのみ再記録され、無変化フレームは前回内容を再アップロード)。
	* - テクスチャ id の解決(UiCore の不透明 id → bindless SRV)は描画時に行う
	*   (フォント atlas は成長で SRV が変わり得るため、shaping 時に固定しない)。
	* - RenderGraph の raster パス内(BeginRendering 中)から Render を呼ぶ契約。
	*/
	/**
	* 描く物(ゲーム UI の DrawList の中身)。描画はゲーム側の UiDrawList を読まず、フレームパケットへ写した配列だけを読む
	* (GameUiFramePacket。配列の寿命はフレームパケットの退役まで)。
	*/
	struct UiDrawSpans final
	{
		Span<const ui::UiVertex> vertices{};
		Span<const uint32_t> indices{};
		Span<const ui::UiDrawCommand> commands{};
		Span<const ui::UiShapeParams> shapes{};
	};

	class UiBatchRenderer final
	{
	public:
		UiBatchRenderer(rhi::Device& device, ImGuiRenderer& imgui);
		~UiBatchRenderer();

		UiBatchRenderer(const UiBatchRenderer&) = delete;
		UiBatchRenderer& operator=(const UiBatchRenderer&) = delete;

		/**
		* contentScale = 論理px→物理pxの倍率(DrawList は論理px、framebuffer は物理px)。
		* origin = 論理座標 (0,0) を置く物理px 位置(既定 0。決めた解像度を窓の中央へ寄せて映すプレビュー用)。
		*/
		void Render(
			rhi::CommandContext& commandContext, const UiDrawSpans& drawList,
			uint32_t framebufferWidth, uint32_t framebufferHeight, float contentScale, Vector2f origin = Vector2f{},
			rhi::TextureFormat targetFormat = rhi::TextureFormat::B8G8R8A8_Unorm);

		/** FreeType アトラス(id 0x40000000〜)の解決元(非所有。null なら ImGui atlas / ゲームテクスチャのみ)。 */
		void SetFontAtlas(const UiFontAtlasUploader* atlas) noexcept { _fontAtlas = atlas; }

	private:
		void CreatePipeline();
		[[nodiscard]] uint32_t ResolveTexture(uint32_t texture) const;

		rhi::Device& _device;
		ImGuiRenderer& _imgui;	// フォントatlas更新(テクスチャ要求処理)の共有先
		const UiFontAtlasUploader* _fontAtlas{ nullptr };
		rhi::PipelineHandle _pipeline{};       // B8G8R8A8
		rhi::PipelineHandle _pipeline10Bit{};  // R10G10B10A2(SDR の 10 bit のバックバッファ。HdrOutput.md §11)
	};
}
