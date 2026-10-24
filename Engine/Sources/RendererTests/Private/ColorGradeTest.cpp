#include <ZnRenderer/PostProcess/ChromaticAberrationParams.h>
#include <ZnRenderer/PostProcess/ColorGradeMath.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>
#include <ZnRenderer/PostProcess/VignetteParams.h>
#include <ZnCore/Math/Vector4.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>

// カラーグレーディングの式(Docs/Design/ColorGrading.md §4)と Params の合成。操作の意味(どこが固定され、どこが動くか)を確かめる。
// GPU の式は TonemapLookGpuTest がこの CPU の参照と比べる。
namespace zen::test
{
	namespace
	{
		using colorgrade::ColorGradeGpuConstants;
		using colorgrade::Float3;

		[[nodiscard]] ColorGradeGpuConstants ConstantsFor(const ColorGradingParams& params)
		{
			return colorgrade::MakeGpuConstants(params);
		}

		/** ACEScct の値 x(3 成分同じ)へ Primaries だけを掛けた結果の r。 */
		[[nodiscard]] float GradeGray(const ColorGradingParams& params, const float x)
		{
			return colorgrade::GradeAcesCct(ConstantsFor(params), Float3{ x, x, x })[0];
		}
	}

	TEST(ColorGrade, DefaultParamsAreInactiveAndLeaveColorUnchanged)
	{
		const ColorGradingParams params{};
		EXPECT_FALSE(params.IsActive());
		const ColorGradeGpuConstants constants{ ConstantsFor(params) };
		EXPECT_EQ(constants.enabled, 0u);
		const Float3 color{ 0.3f, 1.7f, 0.02f };
		const Float3 result{ colorgrade::ApplyColorGradeReference(constants, color) };
		EXPECT_EQ(result, color);
		// ピボットだけ変えても何もしない(コントラスト 1 ではピボットに意味が無い)。
		ColorGradingParams pivotOnly{};
		pivotOnly.pivot = 0.2f;
		EXPECT_FALSE(pivotOnly.IsActive());
	}

	TEST(ColorGrade, AcesCctRoundTripsAndMapsMiddleGray)
	{
		EXPECT_NEAR(colorgrade::AcesCctEncode(0.18f), 0.4135884f, 1.0e-5f);
		for (const float value : { 0.0f, 0.001f, 0.0078125f, 0.18f, 1.0f, 16.0f, 1000.0f })
		{
			EXPECT_NEAR(colorgrade::AcesCctDecode(colorgrade::AcesCctEncode(value)), value, value * 1.0e-4f + 1.0e-6f) << value;
		}
	}

	TEST(ColorGrade, Rec709AndAp1RoundTripAndKeepWhite)
	{
		const colorgrade::Matrix3 roundTrip{ colorgrade::Multiply(colorgrade::Ap1ToRec709(), colorgrade::Rec709ToAp1()) };
		for (int32_t row{ 0 }; row < 3; ++row)
		{
			for (int32_t col{ 0 }; col < 3; ++col)
			{
				EXPECT_NEAR(roundTrip[static_cast<size_t>(row * 3 + col)], row == col ? 1.0f : 0.0f, 1.0e-4f);
			}
		}
		// Rec.709 の白(D65)は AP1 の白(D60)= (1, 1, 1) へ(Bradford で白を合わせているので)。
		const Float3 white{ colorgrade::Transform(colorgrade::Rec709ToAp1(), Float3{ 1.0f, 1.0f, 1.0f }) };
		EXPECT_NEAR(white[0], 1.0f, 2.0e-3f);
		EXPECT_NEAR(white[1], 1.0f, 2.0e-3f);
		EXPECT_NEAR(white[2], 1.0f, 2.0e-3f);
	}

	// 白とみなす光が低い色温度(暖色の光)なら、白は青へ補正される。高い色温度なら赤へ。6500 K は単位行列。
	TEST(ColorGrade, WhiteBalanceCorrectsTowardTheOppositeOfTheLight)
	{
		const colorgrade::Matrix3 identity{ colorgrade::WhiteBalanceAp1(6500.0f, 0.0f) };
		EXPECT_EQ(identity, (colorgrade::Matrix3{ 1, 0, 0, 0, 1, 0, 0, 0, 1 }));
		const Float3 warmLight{ colorgrade::Transform(colorgrade::WhiteBalanceAp1(3200.0f, 0.0f), Float3{ 1.0f, 1.0f, 1.0f }) };
		EXPECT_GT(warmLight[2], warmLight[0] * 1.2f) << "3200 K の光の白は青へ補正される";
		const Float3 coolLight{ colorgrade::Transform(colorgrade::WhiteBalanceAp1(10000.0f, 0.0f), Float3{ 1.0f, 1.0f, 1.0f }) };
		EXPECT_GT(coolLight[0], coolLight[2]) << "10000 K の光の白は赤へ補正される";
		// ティント正 = 緑の光を補正 = マゼンタ寄り(G が下がる)。
		const Float3 greenLight{ colorgrade::Transform(colorgrade::WhiteBalanceAp1(6500.0f, 50.0f), Float3{ 1.0f, 1.0f, 1.0f }) };
		EXPECT_LT(greenLight[1], greenLight[0]);
		EXPECT_LT(greenLight[1], greenLight[2]);
	}

	// Lift は白(1)を固定して黒(0)を動かす。Gain は黒を固定して白を動かす。Gamma は 0 と 1 を固定して中間だけ。Offset は全体。
	TEST(ColorGrade, PrimariesWheelsMoveTheIntendedRange)
	{
		ColorGradingParams lift{};
		lift.lift = Vector4f{ 0.0f, 0.0f, 0.0f, 0.2f };
		EXPECT_NEAR(GradeGray(lift, 0.0f), 0.2f, 1.0e-6f);
		EXPECT_NEAR(GradeGray(lift, 1.0f), 1.0f, 1.0e-6f);

		ColorGradingParams gain{};
		gain.gain = Vector4f{ 1.0f, 1.0f, 1.0f, 1.5f };
		EXPECT_NEAR(GradeGray(gain, 0.0f), 0.0f, 1.0e-6f);
		EXPECT_NEAR(GradeGray(gain, 1.0f), 1.5f, 1.0e-6f);

		ColorGradingParams gamma{};
		gamma.gamma = Vector4f{ 0.0f, 0.0f, 0.0f, 0.3f };
		EXPECT_NEAR(GradeGray(gamma, 0.0f), 0.0f, 1.0e-6f);
		EXPECT_NEAR(GradeGray(gamma, 1.0f), 1.0f, 1.0e-6f);
		EXPECT_GT(GradeGray(gamma, 0.4f), 0.45f) << "正の Gamma で中間が明るくなる";

		ColorGradingParams offset{};
		offset.offset = Vector4f{ 0.0f, 0.0f, 0.0f, 0.1f };
		EXPECT_NEAR(GradeGray(offset, 0.0f), 0.1f, 1.0e-6f);
		EXPECT_NEAR(GradeGray(offset, 0.5f), 0.6f, 1.0e-6f);

		// ホイールの色はチャンネルごと: Gain の r だけ上げると r だけ動く。
		ColorGradingParams redGain{};
		redGain.gain = Vector4f{ 1.2f, 1.0f, 1.0f, 1.0f };
		const Float3 graded{ colorgrade::GradeAcesCct(ConstantsFor(redGain), Float3{ 0.5f, 0.5f, 0.5f }) };
		EXPECT_GT(graded[0], 0.55f);
		EXPECT_NEAR(graded[1], graded[2], 1.0e-6f);
	}

	TEST(ColorGrade, ContrastPivotsAndSaturationKeepsGray)
	{
		ColorGradingParams contrast{};
		contrast.contrast = 1.5f;
		EXPECT_NEAR(GradeGray(contrast, ColorGradingParams::kDefaultPivot), ColorGradingParams::kDefaultPivot, 1.0e-6f);
		EXPECT_LT(GradeGray(contrast, 0.2f), 0.2f);
		EXPECT_GT(GradeGray(contrast, 0.6f), 0.6f);

		ColorGradingParams desaturate{};
		desaturate.saturation = 0.0f;
		const Float3 gray{ colorgrade::GradeAcesCct(ConstantsFor(desaturate), Float3{ 0.6f, 0.3f, 0.1f }) };
		EXPECT_NEAR(gray[0], gray[1], 1.0e-5f);
		EXPECT_NEAR(gray[1], gray[2], 1.0e-5f);

		// 色相の回転は灰色を動かさない。色のある値は回る(360 度で元へ)。
		ColorGradingParams hue{};
		hue.hue = 120.0f;
		const Float3 grayRotated{ colorgrade::GradeAcesCct(ConstantsFor(hue), Float3{ 0.4f, 0.4f, 0.4f }) };
		EXPECT_NEAR(grayRotated[0], 0.4f, 1.0e-5f);
		const Float3 red{ 0.6f, 0.3f, 0.3f };
		const Float3 rotated{ colorgrade::GradeAcesCct(ConstantsFor(hue), red) };
		EXPECT_GT(rotated[1], rotated[0]) << "赤を 120 度回すと緑が最大";
	}

	// 合成: フラグの立った項目だけ寄せる。ホイールは成分ごとに線形。色温度は逆数(mired)空間。非有限は主張しない扱い。
	TEST(ColorGrade, BlendOverriddenRespectsFlagsAndSpaces)
	{
		ColorGradingParams dst{};
		ColorGradingParams src{};
		src.override_gain = true;
		src.gain = Vector4f{ 2.0f, 1.0f, 1.0f, 1.0f };
		src.lift = Vector4f{ 0.0f, 0.0f, 0.0f, 0.5f }; // フラグ無し = 動かない
		src.override_temperature = true;
		src.temperature = 3250.0f;
		ColorGradingParams::BlendOverridden(dst, src, 0.5f);
		EXPECT_NEAR(dst.gain.GetX(), 1.5f, 1.0e-6f);
		EXPECT_TRUE(dst.lift == (Vector4f{ 0.0f, 0.0f, 0.0f, 0.0f }));
		// 6500 K と 3250 K の中間は mired の中間 = 1 / ((1/6500 + 1/3250) / 2) ≒ 4333 K。
		EXPECT_NEAR(dst.temperature, 4333.33f, 1.0f);

		ColorGradingParams nanSource{};
		nanSource.override_contrast = true;
		nanSource.contrast = std::numeric_limits<float>::quiet_NaN();
		ColorGradingParams kept{};
		ColorGradingParams::BlendOverridden(kept, nanSource, 1.0f);
		EXPECT_EQ(kept.contrast, 1.0f) << "NaN は既定値として扱う";
	}

	TEST(ColorGrade, LensParamsSanitizeAndBlend)
	{
		VignetteParams vignette{};
		EXPECT_FALSE(vignette.IsActive());
		VignetteParams strong{};
		strong.override_intensity = true;
		strong.intensity = 5.0f; // 範囲外 → 1
		VignetteParams::BlendOverridden(vignette, strong, 1.0f);
		EXPECT_EQ(vignette.intensity, 1.0f);

		ChromaticAberrationParams chromatic{};
		EXPECT_FALSE(chromatic.IsActive());
		chromatic.intensity = 1.0f;
		EXPECT_EQ(chromatic.Sanitized().intensity, ChromaticAberrationParams::kMaxIntensity);
	}
}

namespace zen::test
{
	// ホイールの 4 項目は型情報にエディタ向けの属性 ColorGradingMode を持つ(詳細パネルがこれでカラーホイールを出す。ColorGrading.md §6)。
	TEST(ColorGrade, WheelFieldsCarryTheColorGradingModeAttribute)
	{
		const TypeInfo& type{ ColorGradingParams::StaticTypeInfo() };
		const auto modeOf = [&type](const std::u8string_view name) -> std::u8string_view
		{
			for (const ReflectedField& field : type.GetFields())
			{
				if (std::u8string_view{ field.name } != name)
				{
					continue;
				}
				for (uint32_t i{ 0 }; i < field.editorMetaCount; ++i)
				{
					if (std::u8string_view{ field.editorMeta[i * 2] } == u8"ColorGradingMode")
					{
						return field.editorMeta[i * 2 + 1];
					}
				}
				return {};
			}
			return u8"<no field>";
		};
		EXPECT_TRUE(modeOf(u8"lift") == u8"Lift");
		EXPECT_TRUE(modeOf(u8"gamma") == u8"Gamma");
		EXPECT_TRUE(modeOf(u8"gain") == u8"Gain");
		EXPECT_TRUE(modeOf(u8"offset") == u8"Offset");
		EXPECT_TRUE(modeOf(u8"contrast").empty()) << "ホイール以外には付かない";
	}
}
