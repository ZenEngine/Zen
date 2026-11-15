#pragma once

#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnUiCore/Text/UiFontAtlas.h>
#include <ZnCore/Containers/Span.h>

#include <vector>

namespace zen
{
	struct UiFontAtlasPageUpdate;

	/**
	* FreeTypeFontProvider のアトラスページ(CPU 側の真実 = ゲーム側)の変更を GPU テクスチャへ反映し、
	* UiCore の不透明テクスチャ id → bindless SRV index の解決を提供する。
	*
	* - ゲーム側のアトラスは読まない。変わったページの画素はフレームパケット(UiFontAtlasFramePacket)で受ける。
	* - Apply はグラフ構築より前(単一スレッド)に呼ぶ契約(ImGuiRenderer::PrepareRender と同じ理由:
	*   CreateTexture/Submit は記録スレッドから呼べない)。
	* - 更新はページ全体を再アップロードする(グリフ追加時のみ起きる。部分更新は後続)。
	* - id 規約: ページ i の id = kFirstTextureId + i(FreeTypeFontProvider の firstAtlasTextureId に渡す)。
	*/
	class UiFontAtlasUploader final
	{
	public:
		/** UiCore テクスチャ id 空間のうち、フォントアトラスページに割り当てる範囲の先頭。 */
		static constexpr uint32_t kFirstTextureId{ 0x40000000u };

		explicit UiFontAtlasUploader(rhi::Device& device);
		~UiFontAtlasUploader();

		UiFontAtlasUploader(const UiFontAtlasUploader&) = delete;
		UiFontAtlasUploader& operator=(const UiFontAtlasUploader&) = delete;

		/** 更新の列を反映する: 未生成ページのテクスチャ生成と、画素のアップロード(単一スレッド・グラフ構築より前)。 */
		void Apply(Span<const UiFontAtlasPageUpdate> updates);

		/** この uploader が管理する id か。 */
		[[nodiscard]] static bool Owns(const uint32_t textureId) noexcept { return textureId >= kFirstTextureId; }

		/** id → bindless SRV index。未知なら invalidIndex。 */
		[[nodiscard]] uint32_t Resolve(uint32_t textureId, uint32_t invalidIndex) const noexcept;

	private:
		struct PageGpu final
		{
			rhi::TextureHandle texture{};
			uint32_t srvIndex{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
		};

		void Upload(const PageGpu& page, const UiFontAtlasPageUpdate& source, bool firstCreate);

		rhi::Device& _device;
		std::vector<PageGpu> _pages;	// index = textureId - kFirstTextureId
	};
}
