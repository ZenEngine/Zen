#include <gtest/gtest.h>

#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnFileSystem/IFileProvider.h>

namespace
{
	class EngineDirectoryOverride final
	{
	public:
		explicit EngineDirectoryOverride(zen::PathView directory)
		{
			zen::Paths::SetEngineDirectory(directory);
		}

		~EngineDirectoryOverride()
		{
			zen::Paths::ResetEngineDirectory();
		}
	};

	TEST(PathsTest, ExecutablePathsAreAbsoluteAndConsistent)
	{
		const zen::Path executablePath{ zen::PlatformProcess::ExecutablePath() };
		const zen::Path executableDirectory{ zen::Paths::ExecutableDirectory() };

		EXPECT_TRUE(zen::PathOps::IsAbsolute(executablePath));
		EXPECT_TRUE(zen::PathOps::IsAbsolute(executableDirectory));
		EXPECT_EQ(zen::PathOps::Parent(executablePath), executableDirectory);
		EXPECT_TRUE(zen::IFileProvider::GetPhysicalProvider().FileExists(executablePath));
	}

	TEST(PathsTest, StandardDirectoriesAreDerivedFromEngineDirectory)
	{
		const zen::Path engineDirectory{ zen::Paths::EngineDirectory() };
		EXPECT_EQ(zen::Paths::AssetDirectory(), zen::PathOps::Combine(engineDirectory, "Assets"));
		EXPECT_EQ(zen::Paths::SavedDirectory(), zen::PathOps::Combine(engineDirectory, "Saved"));
		EXPECT_EQ(zen::PathOps::Filename(engineDirectory), "Engine");
	}

	TEST(PathsTest, EngineDirectoryCanBeOverriddenAndReset)
	{
		const zen::Path discoveredDirectory{ zen::Paths::EngineDirectory() };
		const zen::Path overrideDirectory{
			zen::PathOps::Combine(zen::Paths::SavedDirectory(), "Tests/ZenPathsOverride") };
		{
			const EngineDirectoryOverride override{ overrideDirectory };
			const zen::Path normalizedOverride{ zen::Paths::ConvertToAbsolutePath(overrideDirectory) };
			EXPECT_EQ(zen::Paths::EngineDirectory(), normalizedOverride);
			EXPECT_EQ(zen::Paths::SavedDirectory(), zen::PathOps::Combine(normalizedOverride, "Saved"));
		}
		EXPECT_EQ(zen::Paths::EngineDirectory(), discoveredDirectory);
	}

	TEST(PathsTest, RelativePathsResolveFromExecutableDirectory)
	{
		EXPECT_EQ(
			zen::Paths::ConvertToAbsolutePath("Saved/Logs"),
			zen::PathOps::Combine(zen::Paths::ExecutableDirectory(), "Saved/Logs"));
	}

	TEST(PathsTest, PathOperationsNormalizeSeparatorsAndDotSegments)
	{
		EXPECT_EQ(
			zen::PathOps::Normalize("C:\\Zen\\Engine\\.\\Binaries\\..\\Saved"),
			"C:/Zen/Engine/Saved");
		EXPECT_EQ(zen::PathOps::Parent("C:/Zen/Engine/Saved"), "C:/Zen/Engine");
		EXPECT_EQ(zen::PathOps::Filename("C:/Zen/Engine/Saved"), "Saved");
		EXPECT_EQ(zen::PathOps::Normalize("//server/share/Engine/../Saved"), "//server/share/Saved");
	}

	TEST(PathsTest, CombiningAnAbsolutePathReplacesTheBase)
	{
		EXPECT_EQ(zen::PathOps::Combine("C:/Zen/Engine", "Saved/Logs"), "C:/Zen/Engine/Saved/Logs");
		EXPECT_EQ(zen::PathOps::Combine("C:/Zen/Engine", "D:/External"), "D:/External");
		EXPECT_TRUE(zen::PathOps::IsAbsolute("//server/share"));
		EXPECT_FALSE(zen::PathOps::IsAbsolute("Saved/Logs"));
	}

	TEST(PathsTest, CombinesAnyNumberOfPathSegments)
	{
		EXPECT_EQ(
			zen::PathOps::Combine("C:/Zen", "Engine", "Saved", "Logs", "Zen.log"),
			"C:/Zen/Engine/Saved/Logs/Zen.log");
		EXPECT_EQ(
			zen::PathOps::Combine("C:/Zen", "", "Engine", "", "Saved"),
			"C:/Zen/Engine/Saved");
		EXPECT_EQ(
			zen::PathOps::Combine("C:/Zen", "Engine", "D:/External", "Logs", "Zen.log"),
			"D:/External/Logs/Zen.log");
	}
}
