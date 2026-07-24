#include <ZnCore/Misc/Path.h>
#include <ZnCore/Windows/WindowsProcess.h>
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
		EXPECT_EQ(zen::Paths::AssetDirectory(), zen::PathOps::Combine(engineDirectory, u8"Assets"));
		EXPECT_EQ(zen::Paths::SavedDirectory(), zen::PathOps::Combine(engineDirectory, u8"Saved"));
		EXPECT_EQ(zen::PathOps::Filename(engineDirectory), u8"Engine");
	}

	TEST(PathsTest, EngineDirectoryCanBeOverriddenAndReset)
	{
		const zen::Path discoveredDirectory{ zen::Paths::EngineDirectory() };
		const zen::Path overrideDirectory{
			zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"Tests/ZenPathsOverride") };
		{
			const EngineDirectoryOverride override{ overrideDirectory };
			const zen::Path normalizedOverride{ zen::Paths::ConvertToAbsolutePath(overrideDirectory) };
			EXPECT_EQ(zen::Paths::EngineDirectory(), normalizedOverride);
			EXPECT_EQ(zen::Paths::SavedDirectory(), zen::PathOps::Combine(normalizedOverride, u8"Saved"));
		}
		EXPECT_EQ(zen::Paths::EngineDirectory(), discoveredDirectory);
	}

	TEST(PathsTest, RelativePathsResolveFromExecutableDirectory)
	{
		EXPECT_EQ(
			zen::Paths::ConvertToAbsolutePath(u8"Saved/Logs"),
			zen::PathOps::Combine(zen::Paths::ExecutableDirectory(), u8"Saved/Logs"));
	}

	TEST(PathsTest, PathOperationsNormalizeSeparatorsAndDotSegments)
	{
		EXPECT_EQ(
			zen::PathOps::Normalize(u8"C:\\Zen\\Engine\\.\\Binaries\\..\\Saved"),
			u8"C:/Zen/Engine/Saved");
		EXPECT_EQ(zen::PathOps::Parent(u8"C:/Zen/Engine/Saved"), u8"C:/Zen/Engine");
		EXPECT_EQ(zen::PathOps::Filename(u8"C:/Zen/Engine/Saved"), u8"Saved");
		EXPECT_EQ(zen::PathOps::Normalize(u8"//server/share/Engine/../Saved"), u8"//server/share/Saved");
		EXPECT_EQ(zen::PathOps::Normalize(u8"/Engine/../Saved"), u8"/Saved");
		EXPECT_EQ(zen::PathOps::Parent(u8"file.txt"), u8"");
		EXPECT_EQ(zen::PathOps::Parent(u8"/Saved"), u8"/");
		EXPECT_EQ(zen::PathOps::Parent(u8"C:/Saved"), u8"C:/");
	}

	TEST(PathsTest, CombiningAnAbsolutePathReplacesTheBase)
	{
		EXPECT_EQ(zen::PathOps::Combine(u8"C:/Zen/Engine", u8"Saved/Logs"), u8"C:/Zen/Engine/Saved/Logs");
		EXPECT_EQ(zen::PathOps::Combine(u8"C:/Zen/Engine", u8"D:/External"), u8"D:/External");
		EXPECT_TRUE(zen::PathOps::IsAbsolute(u8"//server/share"));
		EXPECT_FALSE(zen::PathOps::IsAbsolute(u8"Saved/Logs"));
	}

	TEST(PathsTest, CombinesAnyNumberOfPathSegments)
	{
		EXPECT_EQ(
			zen::PathOps::Combine(u8"C:/Zen", u8"Engine", u8"Saved", u8"Logs", u8"Zen.log"),
			u8"C:/Zen/Engine/Saved/Logs/Zen.log");
		EXPECT_EQ(
			zen::PathOps::Combine(u8"C:/Zen", u8"", u8"Engine", u8"", u8"Saved"),
			u8"C:/Zen/Engine/Saved");
		EXPECT_EQ(
			zen::PathOps::Combine(u8"C:/Zen", u8"Engine", u8"D:/External", u8"Logs", u8"Zen.log"),
			u8"D:/External/Logs/Zen.log");
	}
}
