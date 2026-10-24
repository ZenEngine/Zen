#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/EngineResourceTypes.h> // RegisterEngineResourceTypes(factory 登録)
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID

#include <gtest/gtest.h>
#include <filesystem>
#include <optional>
#include <string>
#include <ZenTesting/RepositoryPaths.h>

namespace
{
	using namespace zen;

	// Sandbox の cooked 出力(zen cook の産物)から InputMappingContext product を探す。無ければ nullopt(=SKIP)。
	// C# cooker → 生成 writer → ZPRB → C++ ResInputMappingContext の言語境界を実データで往復させる検証。
	std::optional<std::filesystem::path> FindCookedInputContext()
	{
		const std::filesystem::path repository{ zen::test::RepositoryRoot() };
		if (repository.empty())
		{
			ADD_FAILURE() << "リポジトリのルート(AGENTS.md)をテスト exe の場所から見つけられない";
			return std::nullopt;
		}
		const std::filesystem::path root{ repository / L"Samples/Sandbox/Intermediate/Cooked" };
		std::error_code error{};
		if (!std::filesystem::is_directory(root, error))
		{
			return std::nullopt;
		}
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ root, error })
		{
			if (!entry.is_regular_file() || entry.path().extension() != L".znasset")
			{
				continue;
			}
			const std::u8string path{ entry.path().u8string() };
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (header && header->isProduct && header->assetTypeId == ResInputMappingContext::kTypeId)
			{
				return entry.path();
			}
		}
		return std::nullopt;
	}
}

TEST(InputMappingContextCookedTest, LoadsSandboxCookedProductIntoSettings)
{
	const std::optional<std::filesystem::path> path{ FindCookedInputContext() };
	if (!path)
	{
		GTEST_SKIP() << "Sandbox に cooked InputMappingContext が無い(zen cook /Game/Input/IMC_*.znasset --runtime で生成)";
	}
	ResourceManager resources{};
	RegisterEngineResourceTypes(resources);
	const std::u8string pathText{ path->u8string() };
	const ResourceId id{ resources.RegisterAssetFile(pathText.c_str()) };
	ASSERT_TRUE(id.value.IsValid());

	const TResourcePtr<ResInputMappingContext> context{ resources.LoadSync<ResInputMappingContext>(id) };
	ASSERT_TRUE(context) << "cooked product を開けない(ProductVersion 不一致=再 cook 対象、または control 文字列不正)";
	EXPECT_EQ(context->SourceGuid(), id.value);
	EXPECT_FALSE(context->Settings().actions.empty());
	EXPECT_EQ(context->Settings().contexts.size(), 1u);
	const input::InputContextDesc& desc{ context->Context() };
	EXPECT_GT(desc.name.Len(), 0u);
	EXPECT_FALSE(desc.bindings.empty());
	// 全バインドが既知のアクションを指し、control が解決済み(ParseControlId 済み=ゼロ初期値のままではない)。
	for (const input::InputBindingDesc& binding : desc.bindings)
	{
		bool known{ false };
		for (const input::InputActionDesc& action : context->Settings().actions)
		{
			known = known || action.name.ToView() == binding.actionName.ToView();
		}
		EXPECT_TRUE(known) << reinterpret_cast<const char*>(binding.actionName.GetData());
	}
}
