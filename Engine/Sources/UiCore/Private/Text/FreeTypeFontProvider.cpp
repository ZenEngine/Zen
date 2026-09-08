#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/String.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <ZnUiCore/Text/FreeTypeFontProvider.h>
#include <ZnUiCore/Text/UiUnicode.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include <hb.h>
#include <hb-ft.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <cmath>
#include <cstring>
#include <iterator>
#include <unordered_map>

//----------------------------------------------------------------------
// HarfBuzz のアロケータフック。ZenThirdparty の harfbuzz.lib は hb_malloc_impl 等を
// ZenHarfBuzzMalloc/Calloc/Realloc/Free に define してビルドされており(HB_CUSTOM_MALLOC)、
// リンク時にこの extern "C" 定義へ解決される。Zen の Memory::Allocate(Tag::Ui)へ流す。
//----------------------------------------------------------------------
extern "C" void* ZenHarfBuzzMalloc(size_t size)
{
	return zen::Memory::Allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, zen::Memory::Tag::Ui);
}

extern "C" void* ZenHarfBuzzCalloc(size_t count, size_t size)
{
	if (count != 0 && size > SIZE_MAX / count)
	{
		return nullptr;
	}
	const size_t total{ count * size };
	void* const pointer{ zen::Memory::Allocate(total, __STDCPP_DEFAULT_NEW_ALIGNMENT__, zen::Memory::Tag::Ui) };
	if (pointer != nullptr)
	{
		std::memset(pointer, 0, total);
	}
	return pointer;
}

extern "C" void* ZenHarfBuzzRealloc(void* pointer, size_t size)
{
	return zen::Memory::Reallocate(pointer, size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, zen::Memory::Tag::Ui);
}

extern "C" void ZenHarfBuzzFree(void* pointer)
{
	zen::Memory::Deallocate(pointer);
}

namespace zen::ui
{
	namespace
	{
		//----------------------------------------------------------------------
		// FreeType のアロケータ(FT_Memory)。FT_Init_FreeType(内部で malloc)の代わりに
		// FT_New_Library + FT_Add_Default_Modules で生成し、Memory::Allocate(Tag::Ui)へ流す。
		//----------------------------------------------------------------------
		void* FreeTypeAlloc(FT_Memory /*memory*/, long size)
		{
			return Memory::Allocate(static_cast<size_t>(size), __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Ui);
		}

		void FreeTypeFree(FT_Memory /*memory*/, void* block)
		{
			Memory::Deallocate(block);
		}

		void* FreeTypeRealloc(FT_Memory /*memory*/, long /*currentSize*/, long newSize, void* block)
		{
			return Memory::Reallocate(block, static_cast<size_t>(newSize), __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Ui);
		}

		// FT_Library より長生きする必要がある(静的記憶域)。
		FT_MemoryRec_ GFreeTypeMemory{ nullptr, &FreeTypeAlloc, &FreeTypeFree, &FreeTypeRealloc };

		constexpr uint32_t kMaxShapeCacheEntries{ 4096 };
		constexpr uint32_t kShapeCacheEvictBatch{ 1024 };
		constexpr uint32_t kGlyphPadding{ 1 };

		[[nodiscard]] uint64_t HashBytes(uint64_t hash, const void* data, const std::size_t size) noexcept
		{
			const uint8_t* bytes{ static_cast<const uint8_t*>(data) };
			for (std::size_t i{ 0 }; i < size; ++i)
			{
				hash ^= bytes[i];
				hash *= 0x100000001B3ull;	// FNV-1a
			}
			return hash;
		}

		template<typename T>
		[[nodiscard]] uint64_t HashValue(const uint64_t hash, const T& value) noexcept
		{
			return HashBytes(hash, &value, sizeof(value));
		}

		[[nodiscard]] float FromF26Dot6(const long value) noexcept
		{
			return static_cast<float>(value) / 64.0f;
		}

		/** 1 書体(ファイル)。hb_font は物理ピクセルサイズごとに作る(hb-ft はサイズを font に焼く)。 */
		struct Face final
		{
			FT_Face face{ nullptr };
			String family;
			String path;
			uint32_t weight{ 400 };
			bool italic{ false };
			std::unordered_map<uint32_t, hb_font_t*> hbFonts;	// 物理px → font
			uint32_t currentPixelSize{ 0 };

			~Face()
			{
				for (auto& [size, font] : hbFonts)
				{
					hb_font_destroy(font);
				}
				if (face != nullptr)
				{
					FT_Done_Face(face);
				}
			}

			void SetPixelSize(const uint32_t pixelSize)
			{
				if (currentPixelSize != pixelSize)
				{
					FT_Set_Pixel_Sizes(face, 0, pixelSize);
					currentPixelSize = pixelSize;
				}
			}

			[[nodiscard]] hb_font_t* GetHbFont(const uint32_t pixelSize)
			{
				SetPixelSize(pixelSize);
				const auto it{ hbFonts.find(pixelSize) };
				if (it != hbFonts.end())
				{
					return it->second;
				}
				hb_font_t* const font{ hb_ft_font_create_referenced(face) };
				hb_ft_font_set_load_flags(font, FT_LOAD_DEFAULT);
				hbFonts.emplace(pixelSize, font);
				return font;
			}
		};

		struct GlyphEntry final
		{
			uint32_t page{ 0 };
			UiRect uv{};
			float bearingX{ 0.0f };	// 物理px
			float bearingY{ 0.0f };	// ベースラインからビットマップ上端まで(上が正)
			float width{ 0.0f };
			float height{ 0.0f };
			bool empty{ true };
		};

		struct ShapeCacheEntry final
		{
			String text;
			UiFontDesc font;
			float wrapWidth{ 0.0f };
			float scale{ 1.0f };
			UiShapedText shaped;
			uint64_t lastUse{ 0 };
		};

		struct PageCursor final
		{
			uint32_t shelfX{ 0 };
			uint32_t shelfY{ 0 };
			uint32_t shelfHeight{ 0 };
		};

		/** 段落内 1 グリフの一時表現(シェーピング直後・行分割前。物理px)。 */
		struct PendingGlyph final
		{
			uint32_t faceIndex{ 0 };
			uint32_t glyphIndex{ 0 };
			uint32_t cluster{ 0 };		// 絶対バイト位置
			uint32_t codePoint{ 0 };	// クラスタ先頭の文字(折返し判定用)
			float advance{ 0.0f };
			float offsetX{ 0.0f };
			float offsetY{ 0.0f };
		};

		void CopyShaped(const UiShapedText& source, UiShapedText& destination)
		{
			destination.Reset();
			for (const UiTextRun& run : source.runs)
			{
				UiTextRun& copy{ destination.runs.Emplace() };
				copy.atlasTexture = run.atlasTexture;
				copy.bidiLevel = run.bidiLevel;
				copy.glyphs = run.glyphs;
			}
			destination.clusterIndices = source.clusterIndices;
			destination.placements = source.placements;
			destination.lines = source.lines;
			destination.size = source.size;
		}
	}

	struct FreeTypeFontProvider::Impl final
	{
		FT_Library library{ nullptr };
		TArray<std::unique_ptr<Face>> faces;
		TArray<uint32_t> fallbackOrder;
		String defaultFamily;
		uint32_t firstTextureId{ 0 };
		uint32_t pageSize{ 1024 };
		TArray<UiFontAtlasPage> pages;
		TArray<PageCursor> cursors;
		std::unordered_map<uint64_t, GlyphEntry> glyphs;
		std::unordered_map<uint64_t, ShapeCacheEntry> shapeCache;
		uint64_t useCounter{ 0 };
		uint32_t version{ 0 };
		float contentScale{ 1.0f };
		Stats stats{};
		// 作業バッファ(容量再利用)
		TArray<PendingGlyph> pending;
		TArray<uint32_t> codePoints;		// バイト位置 → コードポイント(先頭バイトのみ有効)
		hb_buffer_t* hbBuffer{ nullptr };

		Impl()
		{
			// FT_Init_FreeType 相当を独自アロケータで行う(FT_New_Library + 既定モジュール登録)。
			if (FT_New_Library(&GFreeTypeMemory, &library) == 0)
			{
				FT_Add_Default_Modules(library);
			}
			else
			{
				library = nullptr;
			}
			hbBuffer = hb_buffer_create();
		}

		~Impl()
		{
			shapeCache.clear();
			faces.Reset();	// FT_Done_Face は FT_Done_Library より前
			if (hbBuffer != nullptr)
			{
				hb_buffer_destroy(hbBuffer);
			}
			if (library != nullptr)
			{
				FT_Done_Library(library); // FT_New_Library で作ったものは FT_Done_FreeType ではなくこちら
			}
		}

		[[nodiscard]] int32_t LoadFace(const StringView path)
		{
			if (library == nullptr)
			{
				return -1;
			}
			const String pathString{ path };
			FT_Face ftFace{ nullptr };
			if (FT_New_Face(library, reinterpret_cast<const char*>(pathString.c_str()), 0, &ftFace) != 0)
			{
				return -1;
			}
			if (!FT_IS_SCALABLE(ftFace))
			{
				FT_Done_Face(ftFace);
				return -1;
			}
			auto face{ std::make_unique<Face>() };
			face->face = ftFace;
			face->path = pathString;
			faces.Add(std::move(face));
			++stats.facesLoaded;
			return static_cast<int32_t>(faces.Num() - 1);
		}

		/** family/weight/italic に最も近い登録書体。無ければ既定ファミリ、それも無ければ最初の書体。 */
		[[nodiscard]] uint32_t ResolveFace(const UiFontDesc& desc) const
		{
			const StringView wanted{ desc.family.IsEmpty() ? defaultFamily.ToView() : desc.family.ToView() };
			int32_t best{ -1 };
			uint32_t bestScore{ 0xFFFFFFFFu };
			for (std::size_t i{ 0 }; i < faces.Num(); ++i)
			{
				const Face& face{ *faces[i] };
				if (face.family.IsEmpty() || !face.family.ToView().Equals(wanted))
				{
					continue;
				}
				const uint32_t weightDistance{ face.weight > desc.weight ? face.weight - desc.weight : desc.weight - face.weight };
				const uint32_t score{ weightDistance + (face.italic != desc.italic ? 1000u : 0u) };
				if (score < bestScore)
				{
					bestScore = score;
					best = static_cast<int32_t>(i);
				}
			}
			if (best < 0)
			{
				// 既定ファミリで再試行(指定ファミリ未登録)。それも無ければ最初の登録書体。
				if (!desc.family.IsEmpty() && !defaultFamily.IsEmpty() && !desc.family.ToView().Equals(defaultFamily.ToView()))
				{
					UiFontDesc fallback{ desc };
					fallback.family = String{};
					return ResolveFace(fallback);
				}
				return 0;
			}
			return static_cast<uint32_t>(best);
		}

		[[nodiscard]] uint32_t FaceForCodePoint(const uint32_t primary, const uint32_t codePoint) const
		{
			if (FT_Get_Char_Index(faces[primary]->face, codePoint) != 0)
			{
				return primary;
			}
			for (const uint32_t index : fallbackOrder)
			{
				if (index != primary && FT_Get_Char_Index(faces[index]->face, codePoint) != 0)
				{
					return index;
				}
			}
			// 登録書体全部も見る(fallback 指定が無い場合の救済)。
			for (std::size_t i{ 0 }; i < faces.Num(); ++i)
			{
				if (i != primary && FT_Get_Char_Index(faces[i]->face, codePoint) != 0)
				{
					return static_cast<uint32_t>(i);
				}
			}
			return primary;
		}

		[[nodiscard]] uint32_t PixelSize(const float logicalSize) const noexcept
		{
			const float physical{ logicalSize * contentScale };
			const uint32_t rounded{ static_cast<uint32_t>(physical + 0.5f) };
			return rounded > 0 ? rounded : 1;
		}

		void AddPage()
		{
			UiFontAtlasPage& page{ pages.Emplace() };
			page.textureId = firstTextureId + static_cast<uint32_t>(pages.Num() - 1);
			page.width = pageSize;
			page.height = pageSize;
			page.pixels.Resize(static_cast<std::size_t>(pageSize) * pageSize * 4);
			std::memset(page.pixels.GetData(), 0, page.pixels.Num());
			cursors.Emplace();
			stats.atlasPages = static_cast<uint32_t>(pages.Num());
		}

		/** width×height を置ける位置を確保する(シェルフパッキング。無ければページ追加)。 */
		[[nodiscard]] bool Allocate(const uint32_t width, const uint32_t height, uint32_t& outPage, uint32_t& outX, uint32_t& outY)
		{
			const uint32_t paddedWidth{ width + kGlyphPadding * 2 };
			const uint32_t paddedHeight{ height + kGlyphPadding * 2 };
			if (paddedWidth > pageSize || paddedHeight > pageSize)
			{
				return false;	// 1 ページに入らない巨大グリフ(サイズ上限として扱う)
			}
			for (int attempt{ 0 }; attempt < 2; ++attempt)
			{
				if (pages.IsEmpty())
				{
					AddPage();
				}
				const uint32_t last{ static_cast<uint32_t>(pages.Num() - 1) };
				PageCursor& cursor{ cursors[last] };
				if (cursor.shelfX + paddedWidth > pageSize)
				{
					// 次のシェルフへ
					cursor.shelfY += cursor.shelfHeight;
					cursor.shelfX = 0;
					cursor.shelfHeight = 0;
				}
				if (cursor.shelfY + paddedHeight <= pageSize)
				{
					outPage = last;
					outX = cursor.shelfX + kGlyphPadding;
					outY = cursor.shelfY + kGlyphPadding;
					cursor.shelfX += paddedWidth;
					cursor.shelfHeight = paddedHeight > cursor.shelfHeight ? paddedHeight : cursor.shelfHeight;
					return true;
				}
				AddPage();	// このページは満杯
			}
			return false;
		}

		[[nodiscard]] const GlyphEntry& GetGlyph(const uint32_t faceIndex, const uint32_t pixelSize, const uint32_t glyphIndex)
		{
			const uint64_t key{ (static_cast<uint64_t>(faceIndex) << 48) | (static_cast<uint64_t>(pixelSize) << 32) | glyphIndex };
			const auto found{ glyphs.find(key) };
			if (found != glyphs.end())
			{
				return found->second;
			}
			GlyphEntry entry{};
			Face& face{ *faces[faceIndex] };
			face.SetPixelSize(pixelSize);
			if (FT_Load_Glyph(face.face, glyphIndex, FT_LOAD_DEFAULT | FT_LOAD_RENDER) == 0)
			{
				const FT_GlyphSlot slot{ face.face->glyph };
				const FT_Bitmap& bitmap{ slot->bitmap };
				if (bitmap.width > 0 && bitmap.rows > 0)
				{
					uint32_t pageIndex{ 0 };
					uint32_t x{ 0 };
					uint32_t y{ 0 };
					if (Allocate(bitmap.width, bitmap.rows, pageIndex, x, y))
					{
						UiFontAtlasPage& page{ pages[pageIndex] };
						for (uint32_t row{ 0 }; row < bitmap.rows; ++row)
						{
							const uint8_t* source{ bitmap.buffer + static_cast<std::ptrdiff_t>(row) * bitmap.pitch };
							uint8_t* destination{ page.pixels.GetData() + (static_cast<std::size_t>(y + row) * page.width + x) * 4 };
							for (uint32_t column{ 0 }; column < bitmap.width; ++column)
							{
								uint8_t coverage{ 0 };
								if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO)
								{
									coverage = (source[column >> 3] & (0x80u >> (column & 7))) != 0 ? 255 : 0;
								}
								else
								{
									coverage = source[column];
								}
								destination[column * 4 + 0] = 255;
								destination[column * 4 + 1] = 255;
								destination[column * 4 + 2] = 255;
								destination[column * 4 + 3] = coverage;
							}
						}
						page.MarkDirty(x, y, bitmap.width, bitmap.rows);
						const float inversePage{ 1.0f / static_cast<float>(pageSize) };
						entry.page = pageIndex;
						entry.uv = UiRect{
							static_cast<float>(x) * inversePage, static_cast<float>(y) * inversePage,
							static_cast<float>(bitmap.width) * inversePage, static_cast<float>(bitmap.rows) * inversePage };
						entry.bearingX = static_cast<float>(slot->bitmap_left);
						entry.bearingY = static_cast<float>(slot->bitmap_top);
						entry.width = static_cast<float>(bitmap.width);
						entry.height = static_cast<float>(bitmap.rows);
						entry.empty = false;
						++stats.glyphsRasterized;
					}
				}
			}
			return glyphs.emplace(key, entry).first->second;
		}

		/** 段落 [begin, end) をシェーピングして pending に積む(物理px)。 */
		void ShapeParagraph(const StringView text, const uint32_t begin, const uint32_t end, const uint32_t primaryFace, const uint32_t pixelSize)
		{
			// 書体ごとのセグメントに分ける(フォールバック)。
			uint32_t segmentStart{ begin };
			uint32_t segmentFace{ 0xFFFFFFFFu };
			std::size_t cursor{ begin };
			while (cursor < end)
			{
				const uint32_t offset{ static_cast<uint32_t>(cursor) };
				const uint32_t codePoint{ UiDecodeUtf8(text, cursor) };
				codePoints[offset] = codePoint;
				const uint32_t faceIndex{ FaceForCodePoint(primaryFace, codePoint) };
				if (segmentFace == 0xFFFFFFFFu)
				{
					segmentFace = faceIndex;
				}
				else if (faceIndex != segmentFace)
				{
					ShapeSegment(text, segmentStart, offset, segmentFace, pixelSize);
					segmentStart = offset;
					segmentFace = faceIndex;
				}
			}
			if (segmentFace != 0xFFFFFFFFu)
			{
				ShapeSegment(text, segmentStart, end, segmentFace, pixelSize);
			}
		}

		void ShapeSegment(const StringView text, const uint32_t begin, const uint32_t end, const uint32_t faceIndex, const uint32_t pixelSize)
		{
			Face& face{ *faces[faceIndex] };
			hb_font_t* const font{ face.GetHbFont(pixelSize) };
			face.SetPixelSize(pixelSize);	// hb-ft は face の現在サイズで送りを引く

			hb_buffer_clear_contents(hbBuffer);
			hb_buffer_add_utf8(hbBuffer, reinterpret_cast<const char*>(text.GetData()), static_cast<int>(text.Len()),
				begin, static_cast<int>(end - begin));
			hb_buffer_guess_segment_properties(hbBuffer);
			hb_buffer_set_direction(hbBuffer, HB_DIRECTION_LTR);	// MVP: LTR 固定(bidiLevel=0)
			hb_buffer_set_cluster_level(hbBuffer, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
			hb_shape(font, hbBuffer, nullptr, 0);

			unsigned int count{ 0 };
			const hb_glyph_info_t* const infos{ hb_buffer_get_glyph_infos(hbBuffer, &count) };
			const hb_glyph_position_t* const positions{ hb_buffer_get_glyph_positions(hbBuffer, nullptr) };
			for (unsigned int i{ 0 }; i < count; ++i)
			{
				PendingGlyph& glyph{ pending.Emplace() };
				glyph.faceIndex = faceIndex;
				glyph.glyphIndex = infos[i].codepoint;
				glyph.cluster = infos[i].cluster;
				glyph.codePoint = codePoints[infos[i].cluster];
				glyph.advance = FromF26Dot6(positions[i].x_advance);
				glyph.offsetX = FromF26Dot6(positions[i].x_offset);
				glyph.offsetY = FromF26Dot6(positions[i].y_offset);
			}
		}

		/**
		* 整形本体。行分割 → グリフ配置 → run/line/placement の出力(論理px)。
		*/
		void ShapeUncached(const StringView text, const UiFontDesc& font, const float wrapWidth, UiShapedText& out)
		{
			out.Reset();
			if (faces.IsEmpty())
			{
				return;
			}
			const uint32_t primaryFace{ ResolveFace(font) };
			const uint32_t pixelSize{ PixelSize(font.size) };
			Face& primary{ *faces[primaryFace] };
			primary.SetPixelSize(pixelSize);
			const float ascent{ FromF26Dot6(primary.face->size->metrics.ascender) };
			const float descent{ -FromF26Dot6(primary.face->size->metrics.descender) };
			const float lineHeight{ [&]
			{
				const float height{ FromF26Dot6(primary.face->size->metrics.height) };
				return height > 0.0f ? height : ascent + descent;
			}() };
			const float inverseScale{ 1.0f / contentScale };
			const bool bounded{ std::isfinite(wrapWidth) && wrapWidth > 0.0f };
			const float physicalWrap{ bounded ? wrapWidth * contentScale : 0.0f };

			codePoints.Resize(text.Len() + 1);
			std::memset(codePoints.GetData(), 0, codePoints.Num() * sizeof(uint32_t));

			float maxLineWidth{ 0.0f };
			uint32_t lineIndex{ 0 };
			uint32_t currentRunPage{ 0xFFFFFFFFu };
			uint32_t glyphTotal{ 0 };

			const auto emitLine{ [&](const uint32_t first, const uint32_t endExclusive)
			{
				const float lineTop{ static_cast<float>(lineIndex) * lineHeight };
				float penX{ 0.0f };
				const uint32_t lineFirstGlyph{ glyphTotal };
				for (uint32_t i{ first }; i < endExclusive; ++i)
				{
					const PendingGlyph& glyph{ pending[i] };
					const float penRounded{ std::round(penX) };
					const GlyphEntry& entry{ GetGlyph(glyph.faceIndex, pixelSize, glyph.glyphIndex) };
					const uint32_t pageTexture{ entry.empty ? (currentRunPage != 0xFFFFFFFFu ? currentRunPage : firstTextureId) : pages[entry.page].textureId };
					if (out.runs.IsEmpty() || (!entry.empty && pageTexture != currentRunPage))
					{
						UiTextRun& run{ out.runs.Emplace() };
						run.atlasTexture = pageTexture;
						run.bidiLevel = 0;
						currentRunPage = pageTexture;
					}
					UiTextRun& run{ out.runs[out.runs.Num() - 1] };
					if (entry.empty)
					{
						run.glyphs.Add(UiGlyphQuad{});
					}
					else
					{
						const float x{ penRounded + glyph.offsetX + entry.bearingX };
						const float y{ lineTop + ascent - glyph.offsetY - entry.bearingY };
						run.glyphs.Add(UiGlyphQuad{
							UiRect{ x * inverseScale, y * inverseScale, entry.width * inverseScale, entry.height * inverseScale },
							entry.uv });
					}
					out.clusterIndices.Add(glyph.cluster);
					out.placements.Add(UiGlyphPlacement{ penRounded * inverseScale, glyph.advance * inverseScale, lineIndex });
					penX += glyph.advance;
					++glyphTotal;
				}
				maxLineWidth = penX > maxLineWidth ? penX : maxLineWidth;
				out.lines.Add(UiLineBox{
					lineTop * inverseScale, lineHeight * inverseScale, ascent * inverseScale,
					lineFirstGlyph, glyphTotal - lineFirstGlyph });
				++lineIndex;
			} };

			// 段落('\n' 区切り)ごとにシェーピングし、行分割して出力する。
			uint32_t paragraphStart{ 0 };
			const uint32_t length{ static_cast<uint32_t>(text.Len()) };
			for (uint32_t i{ 0 }; i <= length; ++i)
			{
				const bool newline{ i < length && text[i] == u8'\n' };
				if (i < length && !newline)
				{
					continue;
				}
				pending.Reset();
				ShapeParagraph(text, paragraphStart, i, primaryFace, pixelSize);

				// 行分割(貪欲)。空白は幅超過の判定から除外し、機会が無ければ文字単位で折る。
				uint32_t lineStart{ 0 };
				const uint32_t count{ static_cast<uint32_t>(pending.Num()) };
				if (count == 0)
				{
					emitLine(0, 0);
				}
				while (lineStart < count)
				{
					uint32_t lineEnd{ count };
					if (bounded)
					{
						float width{ 0.0f };
						uint32_t lastOpportunity{ 0 };
						uint32_t previousCodePoint{ 0 };
						for (uint32_t g{ lineStart }; g < count; ++g)
						{
							const PendingGlyph& glyph{ pending[g] };
							const bool clusterHead{ g == lineStart || glyph.cluster != pending[g - 1].cluster };
							if (clusterHead && g > lineStart && UiIsLineBreakOpportunity(previousCodePoint, glyph.codePoint))
							{
								lastOpportunity = g;
							}
							if (!UiIsWhitespace(glyph.codePoint) && width + glyph.advance > physicalWrap && g > lineStart)
							{
								// 機会があればそこで、無ければクラスタ境界で折る。
								lineEnd = lastOpportunity > lineStart ? lastOpportunity : g;
								// クラスタの途中では折らない。
								while (lineEnd > lineStart && lineEnd < count && pending[lineEnd].cluster == pending[lineEnd - 1].cluster)
								{
									--lineEnd;
								}
								if (lineEnd == lineStart)
								{
									lineEnd = g > lineStart ? g : lineStart + 1;
								}
								break;
							}
							width += glyph.advance;
							if (clusterHead)
							{
								previousCodePoint = glyph.codePoint;
							}
						}
					}
					emitLine(lineStart, lineEnd);
					lineStart = lineEnd;
				}
				paragraphStart = i + 1;
			}

			out.size = Vector2f{ maxLineWidth * inverseScale, static_cast<float>(lineIndex) * lineHeight * inverseScale };
		}

		[[nodiscard]] ShapeCacheEntry& FindOrShape(const StringView text, const UiFontDesc& font, const float wrapWidth)
		{
			uint64_t key{ 0xCBF29CE484222325ull };
			key = HashBytes(key, text.GetData(), text.Len());
			key = HashBytes(key, font.family.ToView().GetData(), font.family.Len());
			key = HashValue(key, font.size);
			key = HashValue(key, font.weight);
			key = HashValue(key, font.italic);
			key = HashValue(key, wrapWidth);
			key = HashValue(key, contentScale);

			auto range{ shapeCache.equal_range(key) };
			for (auto it{ range.first }; it != range.second; ++it)
			{
				ShapeCacheEntry& entry{ it->second };
				if (entry.wrapWidth == wrapWidth && entry.scale == contentScale && entry.font == font && entry.text.ToView().Equals(text))
				{
					entry.lastUse = ++useCounter;
					++stats.shapeCacheHits;
					return entry;
				}
			}
			++stats.shapeCacheMisses;
			if (shapeCache.size() >= kMaxShapeCacheEntries)
			{
				// 古いものから kShapeCacheEvictBatch 個を落とす(閾値=最近使用の並びから概算)。
				const uint64_t keep{ kMaxShapeCacheEntries - kShapeCacheEvictBatch };
				const uint64_t threshold{ useCounter > keep ? useCounter - keep : 0 };
				for (auto it{ shapeCache.begin() }; it != shapeCache.end();)
				{
					it = it->second.lastUse < threshold ? shapeCache.erase(it) : std::next(it);
				}
				if (shapeCache.size() >= kMaxShapeCacheEntries)
				{
					shapeCache.clear();	// 使用世代が偏っていた場合の安全網
				}
			}
			// キー衝突(別テキストで同ハッシュ)は上書き=衝突側を追い出す。
			ShapeCacheEntry& entry{ shapeCache[key] };
			entry.text = String{ text };
			entry.font = font;
			entry.wrapWidth = wrapWidth;
			entry.scale = contentScale;
			entry.lastUse = ++useCounter;
			ShapeUncached(text, font, wrapWidth, entry.shaped);
			return entry;
		}
	};

	FreeTypeFontProvider::FreeTypeFontProvider(const uint32_t firstAtlasTextureId, const uint32_t pageSize)
		: _impl{ std::make_unique<Impl>() }
	{
		_impl->firstTextureId = firstAtlasTextureId;
		_impl->pageSize = pageSize > 64 ? pageSize : 64;
	}

	FreeTypeFontProvider::~FreeTypeFontProvider() = default;

	bool FreeTypeFontProvider::RegisterFont(const StringView family, const uint32_t weight, const bool italic, const StringView filePath)
	{
		const int32_t index{ _impl->LoadFace(filePath) };
		if (index < 0)
		{
			return false;
		}
		Face& face{ *_impl->faces[static_cast<std::size_t>(index)] };
		face.family = String{ family };
		face.weight = weight;
		face.italic = italic;
		if (_impl->defaultFamily.IsEmpty())
		{
			_impl->defaultFamily = String{ family };
		}
		_impl->shapeCache.clear();
		return true;
	}

	bool FreeTypeFontProvider::AddFallbackFont(const StringView filePath)
	{
		const int32_t index{ _impl->LoadFace(filePath) };
		if (index < 0)
		{
			return false;
		}
		_impl->fallbackOrder.Add(static_cast<uint32_t>(index));
		_impl->shapeCache.clear();
		return true;
	}

	void FreeTypeFontProvider::SetDefaultFamily(const StringView family)
	{
		_impl->defaultFamily = String{ family };
		_impl->shapeCache.clear();
	}

	bool FreeTypeFontProvider::HasAnyFont() const noexcept
	{
		return !_impl->faces.IsEmpty();
	}

	void FreeTypeFontProvider::Shape(const StringView text, const UiFontDesc& font, const float wrapWidth, UiShapedText& out)
	{
		if (_impl->faces.IsEmpty())
		{
			out.Reset();
			return;
		}
		CopyShaped(_impl->FindOrShape(text, font, wrapWidth).shaped, out);
	}

	Vector2f FreeTypeFontProvider::MeasureText(const StringView text, const UiFontDesc& font, const float wrapWidth)
	{
		if (_impl->faces.IsEmpty())
		{
			return Vector2f{};
		}
		return _impl->FindOrShape(text, font, wrapWidth).shaped.size;
	}

	uint32_t FreeTypeFontProvider::GetGlyphCacheVersion()
	{
		return _impl->version;
	}

	void FreeTypeFontProvider::SetContentScale(const float scale)
	{
		const float clamped{ scale > 0.1f ? scale : 1.0f };
		if (_impl->contentScale == clamped)
		{
			return;
		}
		_impl->contentScale = clamped;
		// 物理ラスタライズサイズが変わる=過去の整形結果(座標)は全て無効。グリフ自体は
		// サイズ違いのキーで共存できるのでアトラスは保持する。
		_impl->shapeCache.clear();
		++_impl->version;
	}

	Span<UiFontAtlasPage> FreeTypeFontProvider::GetAtlasPages() noexcept
	{
		return Span<UiFontAtlasPage>{ _impl->pages.GetData(), _impl->pages.Num() };
	}

	FreeTypeFontProvider::Stats FreeTypeFontProvider::GetStats() const noexcept
	{
		return _impl->stats;
	}

	float FreeTypeFontProvider::GetContentScale() const noexcept
	{
		return _impl->contentScale;
	}

	float FreeTypeFontProvider::GetLineHeight(const UiFontDesc& font)
	{
		if (_impl->faces.IsEmpty())
		{
			return font.size * 1.2f;
		}
		Face& face{ *_impl->faces[_impl->ResolveFace(font)] };
		face.SetPixelSize(_impl->PixelSize(font.size));
		return FromF26Dot6(face.face->size->metrics.height) / _impl->contentScale;
	}

	float FreeTypeFontProvider::GetAscent(const UiFontDesc& font)
	{
		if (_impl->faces.IsEmpty())
		{
			return font.size;
		}
		Face& face{ *_impl->faces[_impl->ResolveFace(font)] };
		face.SetPixelSize(_impl->PixelSize(font.size));
		return FromF26Dot6(face.face->size->metrics.ascender) / _impl->contentScale;
	}
}
