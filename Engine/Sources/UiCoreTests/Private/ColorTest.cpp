#include <ZnUiCore/Paint/UiVertexColor.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	[[nodiscard]] constexpr uint32_t Pack(const uint32_t r, const uint32_t g, const uint32_t b, const uint32_t a) noexcept
	{
		return r | (g << 8) | (b << 16) | (a << 24);
	}

	TEST(UiColorTest, SrgbDesignValuesSurviveToTheVertexColor)
	{
		// 既定値は「デザイン上の sRGB 値」から作ってリニアで持つ。頂点色で sRGB に戻すので、見た目(8bit 値)は
		// 以前の UiColor(sRGB の値をそのまま詰めていた)と一致する。
		EXPECT_EQ(ToVertexColor(LinearColor::FromSrgb(0.20f, 0.50f, 0.85f, 0.90f)), Pack(51, 128, 217, 230));
		EXPECT_EQ(ToVertexColor(LinearColor::FromSrgb(1.0f, 0.0f, 0.0f, 1.0f)), Pack(255, 0, 0, 255));
		// アルファは色空間を持たない(変換しない)。
		EXPECT_EQ(ToVertexColor(LinearColor{ 0.0f, 0.0f, 0.0f, 0.5f }) >> 24, 128u);
	}

	TEST(UiColorTest, StorageIsLinear)
	{
		// sRGB 0.5 はリニア約 0.214(保存・補間・エディタの色ピッカーはこの値で扱う)。
		const LinearColor color{ LinearColor::FromSrgb(0.5f, 0.5f, 0.5f, 1.0f) };
		EXPECT_NEAR(color.GetR(), 0.2140f, 1e-3f);
		// 範囲外(HDR の発光など)は頂点色では [0,1] にクランプされる。
		EXPECT_EQ(ToVertexColor(LinearColor{ 4.0f, -1.0f, 1.0f, 2.0f }), Pack(255, 0, 255, 255));
	}

	TEST(UiColorTest, AuthoringAssetsLoadWithLinearColorFields)
	{
		// Engine/Assets/UI の手書きマークアップは UiColor(r/g/b/a・sRGB)から LinearColor(_r/_g/_b/_a・リニア)へ移行済み。
		// 型が変わっても読めること(= 読めないフィールドで黙って既定色に落ちていないこと)を実ファイルで確かめる。
		const std::filesystem::path assets{ std::filesystem::path{ __FILE__ }.parent_path() / "../../../Assets/UI" };
		for (const char* name : { "DemoHud.json", "SampleHud.json" })
		{
			std::ifstream file{ assets / name, std::ios::binary };
			ASSERT_TRUE(file.good()) << name;
			std::stringstream text{};
			text << file.rdbuf();
			const std::string json{ text.str() };
			ASSERT_EQ(json.find("\"r\""), std::string::npos) << name << ": 旧形式の色が残っている";
			String error{};
			const std::unique_ptr<UiWidget> tree{ UiLayoutSerializer::LoadFromJson(
				StringView{ reinterpret_cast<const char8_t*>(json.data()), json.size() }, &error) };
			EXPECT_NE(tree, nullptr) << name << ": " << reinterpret_cast<const char*>(error.c_str());
		}
	}
}
