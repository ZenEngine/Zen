#include <gtest/gtest.h>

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
	constexpr size_t BenchmarkElementCount = 1u << 18;
	constexpr size_t BenchmarkRounds = 7;
	constexpr double MaximumAllowedSlowdown = 2.5;

	struct VectorInput final
	{
		zen::Vector3f first;
		zen::Vector3f second;
	};

	std::vector<VectorInput> CreateVectorInputs()
	{
		std::vector<VectorInput> inputs;
		inputs.reserve(BenchmarkElementCount);

		uint32_t state = 0x243f6a88u;
		auto nextFloat = [&state]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		};

		for (size_t index = 0; index < BenchmarkElementCount; ++index)
		{
			inputs.push_back({
				zen::Vector3f(nextFloat() + 0.1f, nextFloat() + 0.1f, nextFloat() + 0.1f),
				zen::Vector3f(nextFloat() * 2.0f - 1.0f, nextFloat() * 2.0f - 1.0f, nextFloat() * 2.0f - 1.0f)
			});
		}
		return inputs;
	}

	ZEN_NOINLINE float RunZenOperations(
		const std::vector<VectorInput>& inputs,
		std::vector<zen::Vector3f>& outputs)
	{
		float checksum = 0.0f;
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const auto& input = inputs[index];
			outputs[index] = zen::Vector3f::Cross(input.first, input.second).NormalizedUnsafe();
			checksum += zen::Vector3f::Dot(outputs[index], input.first);
		}
		return checksum;
	}

	ZEN_NOINLINE float RunDirectXMathOperations(
		const std::vector<VectorInput>& inputs,
		std::vector<DirectX::XMFLOAT3>& outputs)
	{
		float checksum = 0.0f;
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const auto& input = inputs[index];
			const DirectX::XMVECTOR first =
				DirectX::XMVectorSet(input.first.GetX(), input.first.GetY(), input.first.GetZ(), 0.0f);
			const DirectX::XMVECTOR second =
				DirectX::XMVectorSet(input.second.GetX(), input.second.GetY(), input.second.GetZ(), 0.0f);
			const DirectX::XMVECTOR result =
				DirectX::XMVector3Normalize(DirectX::XMVector3Cross(first, second));
			DirectX::XMStoreFloat3(&outputs[index], result);
			checksum += DirectX::XMVectorGetX(DirectX::XMVector3Dot(result, first));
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

	TEST(Vector3PerformanceTest, CoreOperationsHaveNoMajorRegressionAgainstDirectXMath)
	{
#if !defined(ZEN_BUILD_PROFILE) && !defined(ZEN_BUILD_RETAIL)
		GTEST_SKIP() << "Performance comparison requires an optimized Profile or Retail build.";
#else
		const std::vector<VectorInput> inputs = CreateVectorInputs();
		std::vector<zen::Vector3f> zenOutputs(inputs.size(), zen::Vector3f{ zen::forceinit });
		std::vector<DirectX::XMFLOAT3> directXOutputs(inputs.size());
		float zenChecksum = 0.0f;
		float directXChecksum = 0.0f;

		const double zenMilliseconds = MeasureMedianMilliseconds(
			[&]() { return RunZenOperations(inputs, zenOutputs); },
			zenChecksum);
		const double directXMilliseconds = MeasureMedianMilliseconds(
			[&]() { return RunDirectXMathOperations(inputs, directXOutputs); },
			directXChecksum);

		ASSERT_TRUE(std::isfinite(zenChecksum));
		ASSERT_TRUE(std::isfinite(directXChecksum));
		ASSERT_GT(directXMilliseconds, 0.0);
		for (size_t index = 0; index < inputs.size(); index += 4093)
		{
			EXPECT_NEAR(zenOutputs[index].GetX(), directXOutputs[index].x, 2.0e-5f);
			EXPECT_NEAR(zenOutputs[index].GetY(), directXOutputs[index].y, 2.0e-5f);
			EXPECT_NEAR(zenOutputs[index].GetZ(), directXOutputs[index].z, 2.0e-5f);
		}

		const double slowdown = zenMilliseconds / directXMilliseconds;
		EXPECT_LE(slowdown, MaximumAllowedSlowdown)
			<< "Zen=" << zenMilliseconds << " ms, DirectXMath=" << directXMilliseconds
			<< " ms, slowdown=" << slowdown << "x";
#endif
	}
}
