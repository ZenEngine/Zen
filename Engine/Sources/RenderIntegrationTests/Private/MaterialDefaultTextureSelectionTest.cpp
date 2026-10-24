// マテリアルのテクスチャ欄の既定テクスチャの選択(Docs/Design/MaterialDefaultTextures.md §3 の表)。
// MaterialBindingCache::PatchBlock はこの関数で選ぶ(読み込み中 = missing false / 未指定・未解決・読み込み失敗 = missing true)。
#include <gtest/gtest.h>

#include <ZnRenderIntegration/MaterialDefaultTextureSelection.h>

namespace
{
	using zen::MaterialTextureKind;
	using zen::SelectMaterialDefaultTexture;
	using DefaultTexture = zen::RenderTextureSystem::DefaultTexture;

	constexpr uint8_t Kind(const MaterialTextureKind kind)
	{
		return static_cast<uint8_t>(kind);
	}
}

TEST(MaterialDefaultTextureSelection, LoadingUsesNeutralValueOfTheRole)
{
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), false, false), DefaultTexture::Gray);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Linear), false, false), DefaultTexture::Gray);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Normal), false, false), DefaultTexture::FlatNormal);
}

TEST(MaterialDefaultTextureSelection, MissingColorIsMagentaExceptRetail)
{
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), true, false), DefaultTexture::Magenta);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), true, true), DefaultTexture::Gray);
	// 欠落でもリニア欄は中立値、法線欄は陰影を壊さないよう平ら。
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Linear), true, false), DefaultTexture::Gray);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Normal), true, false), DefaultTexture::FlatNormal);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Normal), true, true), DefaultTexture::FlatNormal);
}

// キューブ欄(TextureCube Sample)はキューブの既定を選ぶ(2D の既定を渡すとシェーダが TextureCube として誤った型を読む)。
TEST(MaterialDefaultTextureSelection, CubeSlotUsesCubeDefaults)
{
	constexpr uint8_t kCube{ static_cast<uint8_t>(zen::MaterialTextureDimension::Cube) };
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), false, false, kCube), DefaultTexture::GrayCube);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), true, false, kCube), DefaultTexture::MagentaCube);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), true, true, kCube), DefaultTexture::GrayCube);
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Linear), true, false, kCube), DefaultTexture::GrayCube);
	// 法線のキューブは無い = 灰のキューブ(2D の FlatNormal を返さない)。
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Normal), true, false, kCube), DefaultTexture::GrayCube);
	// 既定の次元は 2D(既存の呼び出しは変わらない)。
	EXPECT_EQ(SelectMaterialDefaultTexture(Kind(MaterialTextureKind::Color), true, false), DefaultTexture::Magenta);
}
