#include <gtest/gtest.h>

#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
	constexpr float CorrectnessTolerance = 2.0e-5f;
	constexpr size_t BenchmarkElementCount = 1u << 18;
	constexpr size_t BenchmarkRounds = 7;
	constexpr double MaximumAllowedSlowdown = 2.5;

	struct RotationInput final
	{
		zen::Vector3f vector;
		zen::Quaternion rotation;
	};

	std::vector<RotationInput> CreateRotationInputs()
	{
		std::vector<RotationInput> inputs;
		inputs.reserve(BenchmarkElementCount);

		uint32_t state = 0x9e3779b9u;
		auto nextFloat = [&state]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		};

		for (size_t index = 0; index < BenchmarkElementCount; ++index)
		{
			const zen::Vector3f vector{
				nextFloat() * 20.0f - 10.0f,
				nextFloat() * 20.0f - 10.0f,
				nextFloat() * 20.0f - 10.0f
			};
			const zen::Quaternion rotation = zen::Quaternion::FromEulerZXYEx(
				nextFloat() * 2.0f - 1.0f,
				nextFloat() * 2.0f - 1.0f,
				nextFloat() * 2.0f - 1.0f);
			inputs.push_back({ vector, rotation });
		}

		return inputs;
	}

	__declspec(noinline) float RunZenRotations(
		const std::vector<RotationInput>& inputs,
		std::vector<zen::Vector3f>& outputs)
	{
		float checksum = 0.0f;
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			outputs[index] = inputs[index].rotation.RotateVector(inputs[index].vector);
			checksum += outputs[index].GetX() + outputs[index].GetY() + outputs[index].GetZ();
		}
		return checksum;
	}

	__declspec(noinline) float RunDirectXMathRotations(
		const std::vector<RotationInput>& inputs,
		std::vector<DirectX::XMFLOAT3>& outputs)
	{
		float checksum = 0.0f;
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const auto& input = inputs[index];
			const DirectX::XMVECTOR vector = DirectX::XMVectorSet(
				input.vector.GetX(),
				input.vector.GetY(),
				input.vector.GetZ(),
				0.0f);
			const DirectX::XMVECTOR rotation = DirectX::XMVectorSet(
				input.rotation.GetX(),
				input.rotation.GetY(),
				input.rotation.GetZ(),
				input.rotation.GetW());
			DirectX::XMStoreFloat3(&outputs[index], DirectX::XMVector3Rotate(vector, rotation));
			checksum += outputs[index].x + outputs[index].y + outputs[index].z;
		}
		return checksum;
	}

	template<typename Function>
	double MeasureMedianMilliseconds(Function&& function, float& checksum)
	{
		std::array<double, BenchmarkRounds> timings{};
		checksum += function();

		for (double& timing : timings)
		{
			const auto start = std::chrono::steady_clock::now();
			checksum += function();
			const auto end = std::chrono::steady_clock::now();
			timing = std::chrono::duration<double, std::milli>(end - start).count();
		}

		std::sort(timings.begin(), timings.end());
		return timings[BenchmarkRounds / 2];
	}

	TEST(QuaternionPerformanceTest, VectorRotationHasNoMajorRegressionAgainstDirectXMath)
	{
#if !defined(ZEN_BUILD_PROFILE) && !defined(ZEN_BUILD_RETAIL)
		GTEST_SKIP() << "Performance comparison requires an optimized Profile or Retail build.";
#else
		const std::vector<RotationInput> inputs = CreateRotationInputs();
		std::vector<zen::Vector3f> zenOutputs(inputs.size(), zen::Vector3f{ zen::forceinit });
		std::vector<DirectX::XMFLOAT3> directXOutputs(inputs.size());

		float zenChecksum = 0.0f;
		float directXChecksum = 0.0f;
		const double zenMilliseconds = MeasureMedianMilliseconds(
			[&]() { return RunZenRotations(inputs, zenOutputs); },
			zenChecksum);
		const double directXMilliseconds = MeasureMedianMilliseconds(
			[&]() { return RunDirectXMathRotations(inputs, directXOutputs); },
			directXChecksum);

		ASSERT_TRUE(std::isfinite(zenChecksum));
		ASSERT_TRUE(std::isfinite(directXChecksum));
		ASSERT_GT(directXMilliseconds, 0.0);

		for (size_t index = 0; index < inputs.size(); index += 4093)
		{
			EXPECT_NEAR(zenOutputs[index].GetX(), directXOutputs[index].x, CorrectnessTolerance);
			EXPECT_NEAR(zenOutputs[index].GetY(), directXOutputs[index].y, CorrectnessTolerance);
			EXPECT_NEAR(zenOutputs[index].GetZ(), directXOutputs[index].z, CorrectnessTolerance);
		}

		const double slowdown = zenMilliseconds / directXMilliseconds;
		EXPECT_LE(slowdown, MaximumAllowedSlowdown)
			<< "Zen=" << zenMilliseconds << " ms, DirectXMath=" << directXMilliseconds
			<< " ms, slowdown=" << slowdown << "x";
#endif
	}
}
