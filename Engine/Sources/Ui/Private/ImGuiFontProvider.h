#pragma once

#include <ZnUiCore/Text/UiFontProvider.h>

namespace zen
{
	/**
	* ImGui 1.92 の動的フォントatlasに相乗りする IUiFontProvider 実装。
	*
	* - LTR・単一run・文字単位折返しのMVP実装(interface は run/cluster/line を持つので、
	*   FreeType+HarfBuzz への差し替えでレイアウト側は不変)。
	* - グリフは FindGlyph が要求時に遅延ラスタライズする(日本語も範囲指定不要)。
	*   atlas への反映は UiBatchRenderer が描画前に ProcessTextureRequests で行う。
	* - ImGuiコンテキスト生成後(ImGuiRenderer 初期化後)にのみ使用できる。
	*/
	class ImGuiFontProvider final : public ui::IUiFontProvider
	{
	public:
		/** UiCore の不透明テクスチャid規約: 1 = ImGuiフォントatlas(描画時に現在のSRVへ解決)。 */
		static constexpr uint32_t kFontAtlasTexture{ 1 };

		void Shape(StringView text, const ui::UiFontDesc& font, float wrapWidth, ui::UiShapedText& out) override;
		[[nodiscard]] Vector2f MeasureText(StringView text, const ui::UiFontDesc& font, float wrapWidth) override;

		/**
		* 動的アトラスの成長/再パック(=既存グリフのUVが全て変わる)を世代として検出する。
		* アトラステクスチャの差し替え・寸法変更が起きたら増える。
		*/
		[[nodiscard]] uint32_t GetGlyphCacheVersion() override;

		/** 論理サイズ×scale で物理ラスタライズし、論理単位のメトリクスを返す(DPI対応)。 */
		void SetContentScale(float scale) override;

	private:
		const void* _lastTexData{ nullptr };
		int _lastTexWidth{ 0 };
		int _lastTexHeight{ 0 };
		uint32_t _version{ 0 };
		float _contentScale{ 1.0f };
	};
}
