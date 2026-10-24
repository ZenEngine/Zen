#pragma once

#include <ZnCore/Containers/StringView.h>
#include <ZnUiCore/Text/UiFontAtlas.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiCoreApi.h>

#include <memory>

namespace zen::ui
{
	/**
	* FreeType(ラスタライズ)+ HarfBuzz(シェーピング)による IUiFontProvider 実装。
	*
	* - 書体は RegisterFont(family, weight, italic, path) で登録し、UiFontDesc の family/weight/italic で
	*   最も近いものを選ぶ。family 空は SetDefaultFamily(未設定なら最初の登録)。
	* - グリフが無い文字は AddFallbackFont の登録順で他の書体から補う(run 分割で表現)。
	* - グリフは「論理サイズ × コンテンツスケール」の物理解像度で整数ピクセルにラスタライズし、
	*   返す座標は論理px(レイアウトは論理、描画はスケール後に 1:1)。ペン位置は物理整数に丸める
	*   (小サイズ日本語の可読性を優先。サブピクセル配置は後続)。
	* - キャッシュ: 整形結果(text/font/scale/wrapWidth をキーに LRU)、グリフ(face/size/gid)、
	*   hb_font(face/size)。世代(GetGlyphCacheVersion)はスケール変更でのみ進む(アトラスは追加のみ)。
	* - 折返し: 単語(空白)+ CJK 文字間(禁則の実用部分集合)+ 収まらない場合は文字単位。'\n' は改行。
	* - スレッド: 呼び出し側スレッド(ゲーム/UI スレッド)専用。
	*/
	class ZNUICORE_API FreeTypeFontProvider final : public IUiFontProvider, public IUiFontAtlasSource
	{
	public:
		struct Stats final
		{
			uint32_t shapeCacheHits{ 0 };
			uint32_t shapeCacheMisses{ 0 };
			uint32_t glyphsRasterized{ 0 };
			uint32_t atlasPages{ 0 };
			uint32_t facesLoaded{ 0 };
		};

		/**
		* firstAtlasTextureId: ページ i の textureId = firstAtlasTextureId + i(描画統合層の id 規約に合わせる)。
		* pageSize: アトラス 1 ページの辺長(px)。
		*/
		explicit FreeTypeFontProvider(uint32_t firstAtlasTextureId, uint32_t pageSize = 1024);
		~FreeTypeFontProvider() override;

		FreeTypeFontProvider(const FreeTypeFontProvider&) = delete;
		FreeTypeFontProvider& operator=(const FreeTypeFontProvider&) = delete;

		//--- 書体登録(ロード失敗は false。以降の呼び出しは登録済み分だけで動く)

		bool RegisterFont(StringView family, uint32_t weight, bool italic, StringView filePath);
		bool AddFallbackFont(StringView filePath);
		void SetDefaultFamily(StringView family);
		[[nodiscard]] bool HasAnyFont() const noexcept;

		//--- IUiFontProvider

		void Shape(StringView text, const UiFontDesc& font, float wrapWidth, UiShapedText& out) override;
		[[nodiscard]] Vector2f MeasureText(StringView text, const UiFontDesc& font, float wrapWidth) override;
		[[nodiscard]] uint32_t GetGlyphCacheVersion() override;
		void SetContentScale(float scale) override;

		//--- IUiFontAtlasSource

		[[nodiscard]] Span<UiFontAtlasPage> GetAtlasPages() noexcept override;

		//--- 診断

		[[nodiscard]] Stats GetStats() const noexcept;
		[[nodiscard]] float GetContentScale() const noexcept;

		/** 論理 size の行送り(ascent+descent+linegap)と ascent。書体が無ければ size ベースの近似。 */
		[[nodiscard]] float GetLineHeight(const UiFontDesc& font);
		[[nodiscard]] float GetAscent(const UiFontDesc& font);

	private:
		struct Impl;
		std::unique_ptr<Impl> _impl;
	};
}
