#include <cstdint>
#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/Archive.h>
#include <gtest/gtest.h>

#include <ZnCore/Misc/Path.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnJson/JsonSerializer.h>

namespace
{
	struct JsonFileData final
	{
		int32_t version{};
		zen::String name{};

		template<typename Archive>
		void Serialize(Archive& archive)
		{
			archive(ZEN_NVP(version), ZEN_NVP(name));
		}
	};

	TEST(JsonFileTest, SavesAndLoadsThroughFileProvider)
	{
		const zen::Path directory{
			zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"Tests/Json") };
		ASSERT_TRUE(
			zen::IFileProvider::GetPhysicalProvider().MakeDirectoryTree(directory));

		const zen::Path path{ zen::PathOps::Combine(directory, u8"RoundTrip.json") };
		const JsonFileData source{
			.version = 3,
			.name = u8"ファイル",
		};
		ASSERT_TRUE(zen::SaveJsonToFile(path, source));

		JsonFileData restored{};
		const zen::JsonResult result{
			zen::LoadJsonFromFile(path, restored) };
		ASSERT_TRUE(result) << reinterpret_cast<const char*>(result.error.c_str());
		EXPECT_EQ(restored.version, source.version);
		EXPECT_EQ(restored.name, source.name);
	}

	TEST(JsonFileTest, ReportsMissingFile)
	{
		const zen::Path path{
			zen::PathOps::Combine(
				zen::Paths::SavedDirectory(),
				u8"Tests/Json/DefinitelyMissing.json") };
		const zen::JsonResult result{ zen::ReadJsonFile(path) };

		EXPECT_FALSE(result);
		EXPECT_FALSE(result.error.IsEmpty());
	}
}
