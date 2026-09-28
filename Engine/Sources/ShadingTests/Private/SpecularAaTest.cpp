#include "ShadingTestFixture.h"
#include "../Shaders/Generated/ShadingTestShaders.h"

#include <cstdint>
#include <vector>

// 幾何スペキュラ AA(ZnShaders.Shading.SpecularAa)がクリアコートの粗さにも掛かることを、出荷シェーダの関数を GPU で
// 呼んで確かめる(ZnShaders.Shading.ClearCoat の FilterClearCoatGeometric。G-Buffer を書く 2 経路が共有する)。
// コートは粗さがごく小さいのが普通 = スペキュラのちらつきが最も出やすい層なので、下地と同じ広げ方が要る。
namespace zen::test
{
	namespace
	{
		// SpecularAa.slang の cbuffer Push と一致。
		struct SpecularAaPush
		{
			uint32_t uavIndex{ 0 };
			uint32_t caseCount{ 0 };
			float strength{ 0.0f };
			uint32_t pad0{ 0 };
		};

		// SpecularAa.slang の出力の並び(ケースごと)。
		constexpr uint32_t kOutputsPerCase{ 6 };
		constexpr uint32_t kBase{ 0 };
		constexpr uint32_t kCoatRoughness{ 1 };
		constexpr uint32_t kCoatAmount{ 2 };
		constexpr uint32_t kCoatEncoded{ 3 };
		constexpr uint32_t kNonCoatEncoded{ 4 };
		constexpr uint32_t kInputRoughness{ 5 };

		// 8 段の粗さ × 4 段の法線の変化(0 = 平坦)。
		constexpr uint32_t kCaseCount{ 32 };
	}

	class SpecularAaTest : public ShadingTest
	{
	protected:
		[[nodiscard]] std::vector<float> Run(const float strength)
		{
			SpecularAaPush push{};
			push.caseCount = kCaseCount;
			push.strength = strength;
			return DispatchAndReadFloats(AsBytes(shaders::g_CsSpecularAa), push, 1, 1, kCaseCount * kOutputsPerCase);
		}
	};

	TEST_F(SpecularAaTest, ClearCoatRoughnessIsFilteredLikeTheBase)
	{
		const std::vector<float> out{ Run(1.0f) };
		for (uint32_t i = 0; i < kCaseCount; ++i)
		{
			const float* const c{ out.data() + i * kOutputsPerCase };
			const uint32_t variation{ i / 8 };
			// コートは下地と同じ入力(同じ法線の微分・同じ強度)で同じ広がり方をする。
			EXPECT_FLOAT_EQ(c[kCoatRoughness], c[kBase]) << "case " << i;
			// 量はそのまま(粗さだけを広げる)。
			EXPECT_FLOAT_EQ(c[kCoatAmount], 0.7f) << "case " << i;
			// G-Buffer に載るのは広げた後の粗さ。
			EXPECT_NEAR(c[kCoatEncoded], c[kCoatRoughness], 1e-6f) << "case " << i;
			// 非コート(x < 0)は符号化で b/a とも 0 のまま(広げた値が漏れない)。
			EXPECT_EQ(c[kNonCoatEncoded], 0.0f) << "case " << i;
			if (variation == 0)
			{
				// 法線が変化しない(平坦)なら広げない。
				EXPECT_NEAR(c[kCoatRoughness], c[kInputRoughness], 1e-6f) << "case " << i;
			}
			else
			{
				// 法線が変化するほど粗くなる(同じ粗さで変化量が 1 段小さいケースより大きい)。
				const float* const smaller{ out.data() + (i - 8) * kOutputsPerCase };
				EXPECT_GT(c[kCoatRoughness], smaller[kCoatRoughness]) << "case " << i;
				EXPECT_GE(c[kCoatRoughness], c[kInputRoughness]) << "case " << i;
			}
		}
	}

	TEST_F(SpecularAaTest, ZeroStrengthLeavesClearCoatRoughnessUntouched)
	{
		const std::vector<float> out{ Run(0.0f) }; // r.SpecularAA 0 相当
		for (uint32_t i = 0; i < kCaseCount; ++i)
		{
			const float* const c{ out.data() + i * kOutputsPerCase };
			EXPECT_FLOAT_EQ(c[kCoatRoughness], c[kInputRoughness]) << "case " << i;
			EXPECT_FLOAT_EQ(c[kBase], c[kInputRoughness]) << "case " << i;
		}
	}
}
