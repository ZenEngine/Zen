#include <gtest/gtest.h>

#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{
	constexpr size_t BenchmarkElementCount = 1u << 20;
	constexpr size_t BenchmarkRounds = 7;
	constexpr double MaximumAllowedSlowdown = 2.5;

	struct MatrixInput final
	{
		zen::Vector3f scale;
		zen::Quaternion rotation;
		zen::Vector3f translation;
	};

	float ReadMatrixElement(const zen::Matrix44f& matrix, size_t element)
	{
		return reinterpret_cast<const float*>(&matrix)[element];
	}

	std::vector<MatrixInput> CreateMatrixInputs()
	{
		std::vector<MatrixInput> inputs;
		inputs.reserve(BenchmarkElementCount);

		uint32_t state = 0xb7e15162u;
		auto nextFloat = [&state]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		};

		for (size_t index = 0; index < BenchmarkElementCount; ++index)
		{
			inputs.push_back({
				zen::Vector3f(nextFloat() + 0.5f, nextFloat() + 0.5f, nextFloat() + 0.5f),
				zen::Quaternion::FromEulerZXYEx(nextFloat(), nextFloat(), nextFloat()),
				zen::Vector3f(nextFloat() * 20.0f - 10.0f, nextFloat() * 20.0f - 10.0f, nextFloat() * 20.0f - 10.0f)
			});
		}
		return inputs;
	}

	ZEN_NOINLINE float RunZenMatrices(
		const std::vector<MatrixInput>& inputs,
		std::vector<zen::Matrix44f>& outputs)
	{
		float checksum = 0.0f;
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const auto& input = inputs[index];
			outputs[index] = zen::Matrix44f::FromScaleRotationTranslation(
				input.scale,
				input.rotation,
				input.translation);
			checksum += ReadMatrixElement(outputs[index], 15);
		}
		return checksum;
	}

	ZEN_NOINLINE float RunDirectXMathMatrices(
		const std::vector<MatrixInput>& inputs,
		std::vector<DirectX::XMFLOAT4X4>& outputs)
	{
		float checksum = 0.0f;
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const auto& input = inputs[index];
			const DirectX::XMVECTOR scale =
				DirectX::XMVectorSet(input.scale.GetX(), input.scale.GetY(), input.scale.GetZ(), 0.0f);
			const DirectX::XMVECTOR rotation = DirectX::XMVectorSet(
				input.rotation.GetX(),
				input.rotation.GetY(),
				input.rotation.GetZ(),
				input.rotation.GetW());
			const DirectX::XMVECTOR translation = DirectX::XMVectorSet(
				input.translation.GetX(),
				input.translation.GetY(),
				input.translation.GetZ(),
				0.0f);
			DirectX::XMStoreFloat4x4(
				&outputs[index],
				DirectX::XMMatrixAffineTransformation(
					scale,
					DirectX::XMVectorZero(),
					rotation,
					translation));
			checksum += outputs[index].m[3][3];
		}
		return checksum;
	}

	DirectX::XMMATRIX LoadAsDirectXMatrix(const zen::Matrix44f& matrix)
	{
		const std::array<float, 16> values{
			std::bit_cast<std::array<float, 16>>(matrix)
		};
		return DirectX::XMMATRIX{
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 0)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 4)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 8)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 12))
		};
	}

	std::vector<zen::Matrix44f> CreateInverseInputs()
	{
		std::vector<zen::Matrix44f> inputs;
		inputs.reserve(BenchmarkElementCount);

		uint32_t state{ 0x9e3779b9u };
		auto nextFloat = [&state]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		};

		for (size_t index = 0; index < BenchmarkElementCount; ++index)
		{
			std::array<float, 16> values{};
			for (size_t element = 0; element < values.size(); ++element)
			{
				values[element] = nextFloat() - 0.5f;
			}
			values[0] += 3.0f;
			values[5] += 3.0f;
			values[10] += 3.0f;
			values[15] += 3.0f;
			inputs.push_back(std::bit_cast<zen::Matrix44f>(values));
		}
		return inputs;
	}

	std::vector<zen::Matrix44f> CreateMultiplyInputs(uint32_t state)
	{
		std::vector<zen::Matrix44f> inputs;
		inputs.reserve(BenchmarkElementCount);

		auto nextFloat = [&state]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		};

		for (size_t index = 0; index < BenchmarkElementCount; ++index)
		{
			inputs.push_back(zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f{
					nextFloat() * 3.0f - 1.5f,
					nextFloat() * 3.0f - 1.5f,
					nextFloat() * 3.0f - 1.5f },
				zen::Quaternion::FromEulerZXYEx(
					nextFloat() * 2.0f - 1.0f,
					nextFloat() * 2.0f - 1.0f,
					nextFloat() * 2.0f - 1.0f),
				zen::Vector3f{
					nextFloat() * 20.0f - 10.0f,
					nextFloat() * 20.0f - 10.0f,
					nextFloat() * 20.0f - 10.0f }));
		}
		return inputs;
	}

	ZEN_NOINLINE float RunZenInverse(
		const std::vector<zen::Matrix44f>& inputs,
		std::vector<zen::Matrix44f>& outputs)
	{
		float checksum{ 0.0f };
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			outputs[index] = inputs[index].InverseFast();
			checksum += ReadMatrixElement(outputs[index], index & 15u);
		}
		return checksum;
	}

	ZEN_NOINLINE float RunZenMultiply(
		const std::vector<zen::Matrix44f>& firstInputs,
		const std::vector<zen::Matrix44f>& secondInputs,
		std::vector<zen::Matrix44f>& outputs)
	{
		float checksum{ 0.0f };
		for (size_t index = 0; index < firstInputs.size(); ++index)
		{
			outputs[index] = firstInputs[index] * secondInputs[index];
			checksum += ReadMatrixElement(outputs[index], index & 15u);
		}
		return checksum;
	}

	ZEN_NOINLINE float RunDirectXMathMultiply(
		const std::vector<zen::Matrix44f>& firstInputs,
		const std::vector<zen::Matrix44f>& secondInputs,
		std::vector<DirectX::XMFLOAT4X4>& outputs)
	{
		float checksum{ 0.0f };
		for (size_t index = 0; index < firstInputs.size(); ++index)
		{
			const DirectX::XMMATRIX first{ LoadAsDirectXMatrix(firstInputs[index]) };
			const DirectX::XMMATRIX second{ LoadAsDirectXMatrix(secondInputs[index]) };
			DirectX::XMStoreFloat4x4(
				&outputs[index],
				DirectX::XMMatrixMultiply(second, first));
			checksum += (&outputs[index].m[0][0])[index & 15u];
		}
		return checksum;
	}

	ZEN_NOINLINE float RunDirectXMathInverse(
		const std::vector<zen::Matrix44f>& inputs,
		std::vector<DirectX::XMFLOAT4X4>& outputs)
	{
		float checksum{ 0.0f };
		for (size_t index = 0; index < inputs.size(); ++index)
		{
			const DirectX::XMMATRIX matrix{ LoadAsDirectXMatrix(inputs[index]) };
			DirectX::XMStoreFloat4x4(
				&outputs[index],
				DirectX::XMMatrixInverse(nullptr, matrix));
			checksum += (&outputs[index].m[0][0])[index & 15u];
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

	TEST(Matrix44PerformanceTest, SrtConstructionHasNoMajorRegressionAgainstDirectXMath)
	{
#if !defined(ZEN_BUILD_PROFILE) && !defined(ZEN_BUILD_RETAIL)
		GTEST_SKIP() << "Performance comparison requires an optimized Profile or Retail build.";
#else
		const std::vector<MatrixInput> inputs = CreateMatrixInputs();
		std::vector<zen::Matrix44f> zenOutputs(inputs.size());
		std::vector<DirectX::XMFLOAT4X4> directXOutputs(inputs.size());
		float zenChecksum = 0.0f;
		float directXChecksum = 0.0f;

		const double zenMilliseconds = MeasureMedianMilliseconds(
			[&]() { return RunZenMatrices(inputs, zenOutputs); },
			zenChecksum);
		const double directXMilliseconds = MeasureMedianMilliseconds(
			[&]() { return RunDirectXMathMatrices(inputs, directXOutputs); },
			directXChecksum);

		ASSERT_TRUE(std::isfinite(zenChecksum));
		ASSERT_TRUE(std::isfinite(directXChecksum));
		ASSERT_GT(directXMilliseconds, 0.0);
		for (size_t index = 0; index < inputs.size(); index += 4093)
		{
			const auto zenValues = std::bit_cast<std::array<float, 16>>(zenOutputs[index]);
			const float* directXValues = &directXOutputs[index].m[0][0];
			for (size_t element = 0; element < zenValues.size(); ++element)
			{
				EXPECT_NEAR(zenValues[element], directXValues[element], 2.0e-5f);
			}
		}

		const double slowdown = zenMilliseconds / directXMilliseconds;
		EXPECT_LE(slowdown, MaximumAllowedSlowdown)
			<< "Zen=" << zenMilliseconds << " ms, DirectXMath=" << directXMilliseconds
			<< " ms, slowdown=" << slowdown << "x";
#endif
	}

	TEST(Matrix44PerformanceTest, MultiplicationComparedWithDirectXMath)
	{
#if !defined(ZEN_BUILD_PROFILE) && !defined(ZEN_BUILD_RETAIL)
		GTEST_SKIP() << "Performance comparison requires an optimized Profile or Retail build.";
#else
		const std::vector<zen::Matrix44f> firstInputs{ CreateMultiplyInputs(0x243f6a88u) };
		const std::vector<zen::Matrix44f> secondInputs{ CreateMultiplyInputs(0x85a308d3u) };
		std::vector<zen::Matrix44f> zenOutputs(firstInputs.size());
		std::vector<DirectX::XMFLOAT4X4> directXOutputs(firstInputs.size());
		float zenChecksum{ 0.0f };
		float directXChecksum{ 0.0f };

		const double zenMilliseconds{ MeasureMedianMilliseconds(
			[&]() { return RunZenMultiply(firstInputs, secondInputs, zenOutputs); },
			zenChecksum) };
		const double directXMilliseconds{ MeasureMedianMilliseconds(
			[&]() { return RunDirectXMathMultiply(firstInputs, secondInputs, directXOutputs); },
			directXChecksum) };

		ASSERT_TRUE(std::isfinite(zenChecksum));
		ASSERT_TRUE(std::isfinite(directXChecksum));
		ASSERT_GT(directXMilliseconds, 0.0);
		for (size_t index = 0; index < firstInputs.size(); index += 4093)
		{
			const std::array<float, 16> zenValues{
				std::bit_cast<std::array<float, 16>>(zenOutputs[index])
			};
			const float* directXValues{ &directXOutputs[index].m[0][0] };
			for (size_t element = 0; element < zenValues.size(); ++element)
			{
				EXPECT_NEAR(zenValues[element], directXValues[element], 3.0e-5f);
			}
		}

		const double ratio{ zenMilliseconds / directXMilliseconds };
		std::printf(
			"Matrix multiply: Zen=%.3f ms, DirectXMath=%.3f ms, ratio=%.3fx\n",
			zenMilliseconds,
			directXMilliseconds,
			ratio);
		EXPECT_LE(ratio, MaximumAllowedSlowdown)
			<< "Zen=" << zenMilliseconds << " ms, DirectXMath=" << directXMilliseconds
			<< " ms, ratio=" << ratio << "x";
#endif
	}

	TEST(Matrix44PerformanceTest, InverseFastComparedWithDirectXMath)
	{
#if !defined(ZEN_BUILD_PROFILE) && !defined(ZEN_BUILD_RETAIL)
		GTEST_SKIP() << "Performance comparison requires an optimized Profile or Retail build.";
#else
		const std::vector<zen::Matrix44f> inputs{ CreateInverseInputs() };
		std::vector<zen::Matrix44f> zenOutputs(inputs.size());
		std::vector<DirectX::XMFLOAT4X4> directXOutputs(inputs.size());
		float zenChecksum{ 0.0f };
		float directXChecksum{ 0.0f };

		const double zenMilliseconds{ MeasureMedianMilliseconds(
			[&]() { return RunZenInverse(inputs, zenOutputs); },
			zenChecksum) };
		const double directXMilliseconds{ MeasureMedianMilliseconds(
			[&]() { return RunDirectXMathInverse(inputs, directXOutputs); },
			directXChecksum) };

		ASSERT_TRUE(std::isfinite(zenChecksum));
		ASSERT_TRUE(std::isfinite(directXChecksum));
		ASSERT_GT(directXMilliseconds, 0.0);
		for (size_t index = 0; index < inputs.size(); index += 4093)
		{
			const std::array<float, 16> zenValues{
				std::bit_cast<std::array<float, 16>>(zenOutputs[index])
			};
			const float* directXValues{ &directXOutputs[index].m[0][0] };
			for (size_t element = 0; element < zenValues.size(); ++element)
			{
				EXPECT_NEAR(zenValues[element], directXValues[element], 3.0e-4f);
			}
		}

		const double ratio{ zenMilliseconds / directXMilliseconds };
		std::printf(
			"Matrix inverse: Zen=%.3f ms, DirectXMath=%.3f ms, ratio=%.3fx\n",
			zenMilliseconds,
			directXMilliseconds,
			ratio);
		EXPECT_LE(ratio, MaximumAllowedSlowdown)
			<< "Zen=" << zenMilliseconds << " ms, DirectXMath=" << directXMilliseconds
			<< " ms, ratio=" << ratio << "x";
#endif
	}
}
