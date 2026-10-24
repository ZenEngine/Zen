#include "Golden.h"

#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>

namespace zen::test
{
	namespace
	{
		[[nodiscard]] Path GoldenPath(const char* goldenName)
		{
			const Path directory{ PathOps::Combine(Paths::EngineDirectory(), u8"Sources/RhiTests/Golden") };
			return PathOps::Combine(directory, reinterpret_cast<const char8_t*>(goldenName));
		}

		[[nodiscard]] Path FailureDirectory()
		{
			const Path directory{ PathOps::Combine(Paths::SavedDirectory(), u8"RhiTests/GoldenFailures") };
			IFileProvider::GetPhysicalProvider().MakeDirectoryTree(directory);
			return directory;
		}

		[[nodiscard]] std::string ToStd(const Path& path)
		{
			return std::string{ reinterpret_cast<const char*>(path.c_str()) };
		}

		[[nodiscard]] bool ReadWholeFile(const Path& path, std::vector<std::byte>& outBytes)
		{
			IFileProvider& provider{ IFileProvider::GetPhysicalProvider() };
			if (!provider.FileExists(path.c_str()))
			{
				return false;
			}
			const std::unique_ptr<IFileHandle> file{ provider.OpenRead(path.c_str()) };
			if (!file)
			{
				return false;
			}
			const int64_t size{ file->Size() };
			if (size < 0)
			{
				return false;
			}
			outBytes.resize(static_cast<size_t>(size));
			return size == 0 || file->ReadExactly(zen::Span<std::byte>{ outBytes.data(), outBytes.size() });
		}

		[[nodiscard]] std::string BaseName(const char* goldenName)
		{
			std::string name{ goldenName };
			const size_t dot{ name.find_last_of('.') };
			return dot == std::string::npos ? name : name.substr(0, dot);
		}
	}

	std::vector<std::byte> LoadGoldenBytes(const char* goldenName)
	{
		std::vector<std::byte> bytes{};
		if (!ReadWholeFile(GoldenPath(goldenName), bytes))
		{
			bytes.clear();
		}
		return bytes;
	}

	::testing::AssertionResult MatchesGolden(const TestImage& actual, const char* goldenName, const ImageCompareOptions& options)
	{
		const Path path{ GoldenPath(goldenName) };
		std::vector<std::byte> encoded{};
		if (!ReadWholeFile(path, encoded))
		{
			return ::testing::AssertionFailure() << "golden を読めません: " << ToStd(path);
		}
		TestImage golden{};
		if (!DecodePng(reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size(), golden))
		{
			return ::testing::AssertionFailure() << "golden の PNG を展開できません: " << ToStd(path);
		}
		if (golden.width != actual.width || golden.height != actual.height)
		{
			return ::testing::AssertionFailure() << goldenName << ": 寸法が違います(golden " << golden.width << "x" << golden.height
				<< " / 実際 " << actual.width << "x" << actual.height << ")";
		}

		// 差分画像: 許容差を超えた画素を赤、許容内の差を暗い黄、一致を黒で塗る。
		TestImage diff{ .width = actual.width, .height = actual.height, .rgba = std::vector<uint8_t>(actual.rgba.size(), 0) };
		const uint32_t channels{ options.compareAlpha ? 4u : 3u };
		uint32_t mismatched{ 0 };
		uint32_t maxDifference{ 0 };
		uint32_t firstX{ 0 };
		uint32_t firstY{ 0 };
		for (uint32_t y{ 0 }; y < actual.height; ++y)
		{
			for (uint32_t x{ 0 }; x < actual.width; ++x)
			{
				const uint8_t* a{ actual.PixelAt(x, y) };
				const uint8_t* g{ golden.PixelAt(x, y) };
				uint32_t pixelDifference{ 0 };
				for (uint32_t c{ 0 }; c < channels; ++c)
				{
					const uint32_t d{ static_cast<uint32_t>(std::abs(static_cast<int32_t>(a[c]) - static_cast<int32_t>(g[c]))) };
					pixelDifference = (std::max)(pixelDifference, d);
				}
				maxDifference = (std::max)(maxDifference, pixelDifference);
				uint8_t* out{ diff.PixelAt(x, y) };
				out[3] = 255;
				if (pixelDifference > options.channelTolerance)
				{
					if (mismatched == 0)
					{
						firstX = x;
						firstY = y;
					}
					++mismatched;
					out[0] = 255;
				}
				else if (pixelDifference > 0)
				{
					out[0] = 64;
					out[1] = 64;
				}
			}
		}

		if (mismatched <= options.maxMismatchedPixels)
		{
			return ::testing::AssertionSuccess();
		}

		const std::string base{ BaseName(goldenName) };
		const Path directory{ FailureDirectory() };
		const Path actualPath{ PathOps::Combine(directory, reinterpret_cast<const char8_t*>((base + ".actual.png").c_str())) };
		const Path diffPath{ PathOps::Combine(directory, reinterpret_cast<const char8_t*>((base + ".diff.png").c_str())) };
		const bool savedActual{ SavePng(actual, ToStd(actualPath).c_str()) };
		const bool savedDiff{ SavePng(diff, ToStd(diffPath).c_str()) };

		const uint8_t* a{ actual.PixelAt(firstX, firstY) };
		const uint8_t* g{ golden.PixelAt(firstX, firstY) };
		return ::testing::AssertionFailure()
			<< goldenName << ": 許容差 " << static_cast<uint32_t>(options.channelTolerance) << " を超える画素が " << mismatched
			<< " 個(許可 " << options.maxMismatchedPixels << ")、最大差 " << maxDifference
			<< "。最初の不一致 (" << firstX << "," << firstY << ") 実際=(" << static_cast<uint32_t>(a[0]) << "," << static_cast<uint32_t>(a[1])
			<< "," << static_cast<uint32_t>(a[2]) << "," << static_cast<uint32_t>(a[3]) << ") golden=(" << static_cast<uint32_t>(g[0]) << ","
			<< static_cast<uint32_t>(g[1]) << "," << static_cast<uint32_t>(g[2]) << "," << static_cast<uint32_t>(g[3]) << ")"
			<< (savedActual && savedDiff ? "。実際/差分: " + ToStd(actualPath) + " / " + ToStd(diffPath) : std::string{ "。結果画像を保存できませんでした" });
	}

	::testing::AssertionResult MatchesGoldenHdr(const TestImageF& actual, const char* goldenName, const HdrCompareOptions& options)
	{
		const Path path{ GoldenPath(goldenName) };
		std::vector<std::byte> encoded{};
		if (!ReadWholeFile(path, encoded))
		{
			return ::testing::AssertionFailure() << "golden を読めません: " << ToStd(path);
		}
		TestImageF golden{};
		if (!DecodeHdr(reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size(), golden))
		{
			return ::testing::AssertionFailure() << "golden の HDR を展開できません: " << ToStd(path);
		}
		if (golden.width != actual.width || golden.height != actual.height)
		{
			return ::testing::AssertionFailure() << goldenName << ": 寸法が違います(golden " << golden.width << "x" << golden.height
				<< " / 実際 " << actual.width << "x" << actual.height << ")";
		}

		uint32_t mismatched{ 0 };
		float maxError{ 0.0f };
		uint32_t firstX{ 0 };
		uint32_t firstY{ 0 };
		for (uint32_t y{ 0 }; y < actual.height; ++y)
		{
			for (uint32_t x{ 0 }; x < actual.width; ++x)
			{
				const float* a{ actual.PixelAt(x, y) };
				const float* g{ golden.PixelAt(x, y) };
				// RGBE は 3 成分で指数を共有するので、誤差の基準は画素の最大成分。
				const float scale{ (std::max)({ std::fabs(g[0]), std::fabs(g[1]), std::fabs(g[2]) }) };
				const float tolerance{ (std::max)(options.absoluteTolerance, options.relativeTolerance * scale) };
				bool bad{ false };
				for (uint32_t c{ 0 }; c < 3; ++c)
				{
					const float error{ std::fabs(a[c] - g[c]) };
					maxError = (std::max)(maxError, error);
					bad = bad || !(error <= tolerance); // NaN も不一致
				}
				if (bad)
				{
					if (mismatched == 0)
					{
						firstX = x;
						firstY = y;
					}
					++mismatched;
				}
			}
		}

		if (mismatched <= options.maxMismatchedPixels)
		{
			return ::testing::AssertionSuccess();
		}

		const Path actualPath{ PathOps::Combine(FailureDirectory(), reinterpret_cast<const char8_t*>((BaseName(goldenName) + ".actual.hdr").c_str())) };
		const bool saved{ SaveHdr(actual, ToStd(actualPath).c_str()) };
		const float* a{ actual.PixelAt(firstX, firstY) };
		const float* g{ golden.PixelAt(firstX, firstY) };
		return ::testing::AssertionFailure()
			<< goldenName << ": 許容外の画素が " << mismatched << " 個(許可 " << options.maxMismatchedPixels << ")、最大誤差 " << maxError
			<< "。最初の不一致 (" << firstX << "," << firstY << ") 実際=(" << a[0] << "," << a[1] << "," << a[2]
			<< ") golden=(" << g[0] << "," << g[1] << "," << g[2] << ")"
			<< (saved ? "。実際: " + ToStd(actualPath) : std::string{ "。結果画像を保存できませんでした" });
	}

	::testing::AssertionResult MatchesGoldenBytes(zen::Span<const std::byte> actual, const char* goldenName)
	{
		const Path path{ GoldenPath(goldenName) };
		std::vector<std::byte> golden{};
		if (!ReadWholeFile(path, golden))
		{
			return ::testing::AssertionFailure() << "golden を読めません: " << ToStd(path);
		}
		if (golden.size() != actual.size())
		{
			return ::testing::AssertionFailure() << goldenName << ": サイズが違います(golden " << golden.size() << " / 実際 " << actual.size() << " バイト)";
		}
		for (size_t i{ 0 }; i < golden.size(); ++i)
		{
			if (golden[i] != actual[i])
			{
				return ::testing::AssertionFailure() << goldenName << ": オフセット " << i << " で不一致(実際 0x" << std::hex
					<< static_cast<uint32_t>(actual[i]) << " / golden 0x" << static_cast<uint32_t>(golden[i]) << ")";
			}
		}
		return ::testing::AssertionSuccess();
	}
}
