#include <gtest/gtest.h>

#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Math/RandomStream.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Engine.products.generated.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

// ZPRB の「開くときに一度だけ全部検証」(Docs/Design/ProductVerifyOnce.md)。
// 生成された ProductTraits<T>::VerifyReferences が root から届く全参照を見ていることを、**生成器と独立に書いた参照の位置の表**
// で確かめる(生成器と同じ分類でテストを作ると、両方が同じものを見落としても通るため)。
namespace
{
	using namespace zen;

	/** 全 span を空でなくした MaterialProduct(要素の中の文字列も全部ある)。 */
	std::vector<std::byte> BuildFullMaterial(std::u8string_view textureName = u8"Albedo")
	{
		ProductBlobBuilder<MaterialProduct> builder{};
		MaterialProductTexture texture{};
		texture.name = builder.AppendString(textureName);
		MaterialProductParameter parameter{};
		parameter.name = builder.AppendString(u8"Roughness");
		MaterialProductCollectionRef collection{};
		collection.parameterName = builder.AppendString(u8"WindStrength");
		const MaterialProductRtSource rtSource{};
		const MaterialProductValueOverride valueOverride{};
		const MaterialProductTextureOverride textureOverride{};

		MaterialProduct& root{ builder.Root() };
		root.sourceHash = builder.AppendString(u8"CAFEBABE");
		root.textures = builder.Append(Span<const MaterialProductTexture>{ &texture, 1 });
		root.parameters = builder.Append(Span<const MaterialProductParameter>{ &parameter, 1 });
		root.collections = builder.Append(Span<const MaterialProductCollectionRef>{ &collection, 1 });
		root.rtSources = builder.Append(Span<const MaterialProductRtSource>{ &rtSource, 1 });
		root.valueOverrides = builder.Append(Span<const MaterialProductValueOverride>{ &valueOverride, 1 });
		root.textureOverrides = builder.Append(Span<const MaterialProductTextureOverride>{ &textureOverride, 1 });
		return builder.Finish();
	}

	const MaterialProduct& RootOf(const std::vector<std::byte>& blob)
	{
		return *reinterpret_cast<const MaterialProduct*>(blob.data() + sizeof(ProductBlobHeader));
	}

	/** 参照(offset u32 + count/length u32)の blob 内の位置と名前。 */
	struct ReferenceSite final
	{
		const char* name;
		size_t position;
	};

	/**
	* MaterialProduct の全参照の位置(手で書いた期待値)。型に参照を足したら、ここにも足す
	* (型が変わったことは下の ReferenceTableWasReviewedForTheCurrentLayout が版の固定値で知らせる)。
	*/
	std::vector<ReferenceSite> AllReferenceSites(const std::vector<std::byte>& blob)
	{
		const MaterialProduct& root{ RootOf(blob) };
		constexpr size_t kRoot{ sizeof(ProductBlobHeader) };
		return {
			{ "sourceHash", kRoot + offsetof(MaterialProduct, sourceHash) },
			{ "textures", kRoot + offsetof(MaterialProduct, textures) },
			{ "parameters", kRoot + offsetof(MaterialProduct, parameters) },
			{ "collections", kRoot + offsetof(MaterialProduct, collections) },
			{ "rtSources", kRoot + offsetof(MaterialProduct, rtSources) },
			{ "valueOverrides", kRoot + offsetof(MaterialProduct, valueOverrides) },
			{ "textureOverrides", kRoot + offsetof(MaterialProduct, textureOverrides) },
			{ "textures[0].name", root.textures.offset + offsetof(MaterialProductTexture, name) },
			{ "parameters[0].name", root.parameters.offset + offsetof(MaterialProductParameter, name) },
			{ "collections[0].parameterName", root.collections.offset + offsetof(MaterialProductCollectionRef, parameterName) },
		};
	}

	std::optional<ProductView<MaterialProduct>> OpenCopy(const std::vector<std::byte>& bytes, ProductStorage& storage)
	{
		storage = ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
		return ProductView<MaterialProduct>::Open(storage.Bytes());
	}

	TEST(ProductVerifyOnceTest, IntactBlobOpensAndResolvesEveryReference)
	{
		const std::vector<std::byte> bytes{ BuildFullMaterial() };
		ProductStorage storage{};
		const std::optional<ProductView<MaterialProduct>> view{ OpenCopy(bytes, storage) };
		ASSERT_TRUE(view.has_value());
		const MaterialProduct& root{ view->Root() };
		EXPECT_EQ(view->Resolve(root.sourceHash), std::u8string_view{ u8"CAFEBABE" });
		ASSERT_EQ(view->Resolve(root.textures).size(), 1u);
		EXPECT_EQ(view->Resolve(view->Resolve(root.textures)[0].name), std::u8string_view{ u8"Albedo" });
		EXPECT_EQ(view->Resolve(view->Resolve(root.parameters)[0].name), std::u8string_view{ u8"Roughness" });
		EXPECT_EQ(view->Resolve(view->Resolve(root.collections)[0].parameterName), std::u8string_view{ u8"WindStrength" });
		EXPECT_EQ(view->Resolve(root.rtSources).size(), 1u);
		EXPECT_EQ(view->Resolve(root.valueOverrides).size(), 1u);
		EXPECT_EQ(view->Resolve(root.textureOverrides).size(), 1u);
	}

	TEST(ProductVerifyOnceTest, ReferenceTableWasReviewedForTheCurrentLayout)
	{
		// 表は MaterialProduct の宣言(span 6 + 文字列 1、要素の文字列 3 = 10 か所)を読んで書いた。レイアウトの版
		// (span 要素の版も畳んでいる)を固定しておき、型が変わったらここで割れる = 表を見直してから値を更新する。
		// (生成された kSize などと比べても、再生成で一緒に変わるので見直しの合図にならない。)
		const std::vector<std::byte> bytes{ BuildFullMaterial() };
		EXPECT_EQ(AllReferenceSites(bytes).size(), 10u);
		// 2026-10-09: surfaceBakeShaderChunk(u32)/ surfaceContextReads(u8)を追加(RtSurfaceBake.md。参照ではない = 表は 10 か所のまま)。
		// 2026-11-01: MaterialProductRtSource に vertexColor(u8)を追加(MeshletCookQuality.md §60。参照ではない = 表は 10 か所のまま)。
		// 2026-11-15: フィールドの識別を番号から名前へ変えた(ZNPROPERTY(Field = N) の廃止)ので版のハッシュだけが変わった。
		// 宣言の差分はフィールドの注釈と flags の定数の追加だけで、フィールドの増減は無い(blob のバイト列も版以外は同一)= 表は 10 か所のまま。
		// 2026-11-30: MaterialProductTexture に uvScale(float)/ uvScaleParamOffset(u32 = パラメータブロックの中の位置。product の参照ではなく、
		// 範囲は ResMaterial の読み込みが検証する)を追加(VideoMemoryBudget.md §8.5)。参照ではない = 表は 10 か所のまま。
		EXPECT_EQ(ProductTraits<MaterialProduct>::kVersion, 0x93E43722u)
			<< "MaterialProduct のレイアウトが変わった: AllReferenceSites の表に参照の増減が無いか見直してから、この値を更新する";
	}

	TEST(ProductVerifyOnceTest, AnySingleBrokenReferenceFailsOpen)
	{
		// どれか 1 つの検証を生成し忘れたら、その参照の行で Open が成功して落ちる(生成の検出力)。
		const std::vector<std::byte> intact{ BuildFullMaterial() };
		for (const ReferenceSite& site : AllReferenceSites(intact))
		{
			for (const uint32_t badOffset : { 0xFFFFFF00u, 8u /* header の中 */ })
			{
				std::vector<std::byte> bytes{ intact };
				std::memcpy(bytes.data() + site.position, &badOffset, sizeof(badOffset));
				ProductStorage storage{};
				EXPECT_FALSE(OpenCopy(bytes, storage).has_value()) << site.name << " offset " << badOffset;
			}
			// 個数・長さを伸ばして終端を超える。
			std::vector<std::byte> bytes{ intact };
			const uint32_t huge{ 0x40000000u };
			std::memcpy(bytes.data() + site.position + 4, &huge, sizeof(huge));
			ProductStorage storage{};
			EXPECT_FALSE(OpenCopy(bytes, storage).has_value()) << site.name << " count";
		}
	}

	TEST(ProductVerifyOnceTest, MisalignedSpanFailsOpen)
	{
		// MaterialProductTexture は Guid を含む = 8B 整列。
		std::vector<std::byte> bytes{ BuildFullMaterial() };
		const uint32_t misaligned{ RootOf(bytes).textures.offset + 1u };
		std::memcpy(bytes.data() + sizeof(ProductBlobHeader) + offsetof(MaterialProduct, textures), &misaligned, sizeof(misaligned));
		ProductStorage storage{};
		EXPECT_FALSE(OpenCopy(bytes, storage).has_value());
	}

	TEST(ProductVerifyOnceTest, EmptyReferencesIgnoreTheirOffset)
	{
		// 空(count / length = 0)は offset を見ない(書き手は空に任意の offset を書いてよい。既存 blob との互換)。
		ProductBlobBuilder<MaterialProduct> builder{};
		builder.Root().textures = ProductSpan<MaterialProductTexture>{ 0xFFFFFFFFu, 0u };
		builder.Root().sourceHash = ProductStringRef{ 0xFFFFFFFFu, 0u };
		const std::vector<std::byte> bytes{ builder.Finish() };
		ProductStorage storage{};
		const std::optional<ProductView<MaterialProduct>> view{ OpenCopy(bytes, storage) };
		ASSERT_TRUE(view.has_value());
		EXPECT_TRUE(view->Resolve(view->Root().textures).empty());
		EXPECT_TRUE(view->Resolve(view->Root().sourceHash).empty());
	}

	TEST(ProductVerifyOnceTest, InvalidUtf8InAnElementStringFailsOpen)
	{
		std::vector<std::byte> bytes{ BuildFullMaterial() };
		ProductStorage storage{};
		ASSERT_TRUE(OpenCopy(bytes, storage).has_value());

		const MaterialProductTexture& texture{
			*reinterpret_cast<const MaterialProductTexture*>(bytes.data() + RootOf(bytes).textures.offset) };
		bytes[texture.name.offset + 1] = std::byte{ 0xFF };
		EXPECT_FALSE(OpenCopy(bytes, storage).has_value());
	}

	TEST(ProductVerifyOnceTest, SharedLongStringsHitTheVerificationBudget)
	{
		// 書き手は文字列を共有しないが、規則は共有を禁じていない。多数の要素が同じ長い文字列を指すと、検証は参照ごとに
		// やり直す = blob に比べて検証量が膨らむ。上限を超えたら Open 失敗(同じ数の参照が別々の短い文字列なら通る)。
		const std::u8string longName(8192, u8'a');
		constexpr uint32_t kElements{ 256 };

		ProductBlobBuilder<MaterialProduct> shared{};
		const ProductStringRef name{ shared.AppendString(longName) };
		std::vector<MaterialProductTexture> textures(kElements);
		for (MaterialProductTexture& texture : textures)
		{
			texture.name = name;
		}
		shared.Root().textures = shared.Append(Span<const MaterialProductTexture>{ textures.data(), textures.size() });
		ProductStorage storage{};
		EXPECT_FALSE(OpenCopy(shared.Finish(), storage).has_value());

		ProductBlobBuilder<MaterialProduct> distinct{};
		for (MaterialProductTexture& texture : textures)
		{
			texture.name = distinct.AppendString(u8"Albedo");
		}
		distinct.Root().textures = distinct.Append(Span<const MaterialProductTexture>{ textures.data(), textures.size() });
		EXPECT_TRUE(OpenCopy(distinct.Finish(), storage).has_value());
	}

	TEST(ProductVerifyOnceTest, RandomCorruptionNeverOpensWithAnOutOfRangeReference)
	{
		// ランダムにバイトを書き換えた blob: Open が成功したなら、全参照が blob の中に収まる(Resolve は範囲外で fatal)。
		const std::vector<std::byte> intact{ BuildFullMaterial() };
		RandomStream random{ 0xC0FFEEu };
		uint32_t opened{ 0 };
		for (uint32_t trial{ 0 }; trial < 4000; ++trial)
		{
			std::vector<std::byte> bytes{ intact };
			const uint32_t flips{ 1u + random.NextU32(4u) };
			for (uint32_t i{ 0 }; i < flips; ++i)
			{
				// header(16B)は壊すと版・大きさの照合で必ず落ちるので、root と tail を狙う。
				const uint32_t at{ static_cast<uint32_t>(sizeof(ProductBlobHeader))
					+ random.NextU32(static_cast<uint32_t>(bytes.size() - sizeof(ProductBlobHeader))) };
				bytes[at] = static_cast<std::byte>(random.NextU32(256u));
			}
			ProductStorage storage{};
			const std::optional<ProductView<MaterialProduct>> view{ OpenCopy(bytes, storage) };
			if (!view)
			{
				continue;
			}
			++opened;
			const MaterialProduct& root{ view->Root() };
			(void)view->Resolve(root.sourceHash);
			for (const MaterialProductTexture& texture : view->Resolve(root.textures))
			{
				EXPECT_TRUE(IsValidUtf8(view->Resolve(texture.name)));
			}
			for (const MaterialProductParameter& parameter : view->Resolve(root.parameters))
			{
				EXPECT_TRUE(IsValidUtf8(view->Resolve(parameter.name)));
			}
			for (const MaterialProductCollectionRef& collection : view->Resolve(root.collections))
			{
				EXPECT_TRUE(IsValidUtf8(view->Resolve(collection.parameterName)));
			}
			(void)view->Resolve(root.rtSources);
			(void)view->Resolve(root.valueOverrides);
			(void)view->Resolve(root.textureOverrides);
		}
		// 参照でない値(フラグ・GUID・文字列の中身の ASCII)の書き換えは開けるはず = 検証が何でも拒否しているのではない。
		EXPECT_GT(opened, 0u);
	}
}
