// マテリアルの UV の倍率(product の uvScale / uvScaleParamOffset)から、テクスチャストリーミングの見積もりへ渡す逆数を出す
// (Docs/Design/VideoMemoryBudget.md §8.5)。MaterialBindingCache::ApplyBlockDerivedFields はこの関数で
// MeshMaterialBinding::streamingTextureInvUvScales を埋める。
#include <gtest/gtest.h>

#include <ZnRenderIntegration/MaterialStreamingUvScale.h>

#include <array>
#include <cstring>
#include <limits>

namespace
{
	using zen::MaterialProductTexture;
	using zen::MaterialStreamingInvUvScale;
	using zen::Span;

	[[nodiscard]] MaterialProductTexture Texture(const float uvScale, const uint32_t paramOffset = 0xFFFFFFFFu)
	{
		MaterialProductTexture texture{};
		texture.uvScale = uvScale;
		texture.uvScaleParamOffset = paramOffset;
		return texture;
	}

	// 16 B のブロック。offset 8 に value を置く。
	[[nodiscard]] std::array<std::byte, 16> BlockWith(const float value)
	{
		std::array<std::byte, 16> block{};
		std::memcpy(block.data() + 8, &value, sizeof(value));
		return block;
	}
}

// 向き: 4 回タイリングなら 1/4(= 見積もりの「UV 1 単位あたりのピクセル数」が 1/4 = 2 段粗い)。
TEST(MaterialStreamingUvScale, ConstantScaleIsInverted)
{
	const Span<const std::byte> none{};
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(1.0f), none), 1.0f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(4.0f), none), 0.25f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(0.5f), none), 2.0f);
}

// パラメータの値は焼いたブロックから読む(インスタンスの上書きに追従する)。符号は倍率に関係ない。
TEST(MaterialStreamingUvScale, ParameterIsReadFromTheBlock)
{
	const std::array<std::byte, 16> three{ BlockWith(3.0f) };
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(2.0f, 8u), Span<const std::byte>{ three.data(), three.size() }), 1.0f / 6.0f);
	const std::array<std::byte, 16> overridden{ BlockWith(-0.5f) };
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(2.0f, 8u), Span<const std::byte>{ overridden.data(), overridden.size() }), 1.0f);
}

// 壊れた値・範囲外のオフセットは倍率なし。極端な値は 1/64〜64 倍で頭打ち。
TEST(MaterialStreamingUvScale, BrokenValuesFallBackAndExtremesAreClamped)
{
	const Span<const std::byte> none{};
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(0.0f), none), 1.0f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(-2.0f), none), 1.0f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(std::numeric_limits<float>::quiet_NaN()), none), 1.0f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(std::numeric_limits<float>::infinity()), none), 1.0f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(1000.0f), none), 1.0f / 64.0f);
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(0.001f), none), 64.0f);

	const std::array<std::byte, 16> block{ BlockWith(3.0f) };
	const Span<const std::byte> span{ block.data(), block.size() };
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(2.0f, 13u), span), 1.0f) << "ブロックの端をまたぐ";
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(2.0f, 4096u), span), 1.0f) << "ブロックの外";
	const std::array<std::byte, 16> zero{ BlockWith(0.0f) };
	EXPECT_FLOAT_EQ(MaterialStreamingInvUvScale(Texture(2.0f, 8u), Span<const std::byte>{ zero.data(), zero.size() }), 1.0f) << "パラメータが 0";
}
