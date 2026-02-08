#include <gtest/gtest.h>
#include <ZnMinimalCore/ConsoleVariable.h>

using namespace zen;

// 静的変数として定義されたAutoConsoleVariable
// コンストラクタの副作用（レジストリへの登録）により、
// コンパイラ属性なしでもリンカーの最適化で削除されない
static AutoConsoleVariable<int32_t> GTestIntVariable(u8"test.int", 42, u8"Test integer variable");
static AutoConsoleVariable<float> GTestFloatVariable(u8"test.float", 3.14f, u8"Test float variable");
static AutoConsoleVariable<bool> GTestBoolVariable(u8"test.bool", true, u8"Test bool variable");

TEST(ConsoleVariableTest, AutoRegistration)
{
	// 自動登録された変数がレジストリに存在することを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();
	
	auto* intVar = registry.FindVariable(u8"test.int");
	ASSERT_NE(intVar, nullptr);
	EXPECT_STREQ(reinterpret_cast<const char*>(intVar->GetName()), "test.int");
	EXPECT_EQ(intVar->GetType(), ConsoleVariableType::Int);

	auto* floatVar = registry.FindVariable(u8"test.float");
	ASSERT_NE(floatVar, nullptr);
	EXPECT_STREQ(reinterpret_cast<const char*>(floatVar->GetName()), "test.float");
	EXPECT_EQ(floatVar->GetType(), ConsoleVariableType::Float);

	auto* boolVar = registry.FindVariable(u8"test.bool");
	ASSERT_NE(boolVar, nullptr);
	EXPECT_STREQ(reinterpret_cast<const char*>(boolVar->GetName()), "test.bool");
	EXPECT_EQ(boolVar->GetType(), ConsoleVariableType::Bool);
}

TEST(ConsoleVariableTest, DefaultValues)
{
	// デフォルト値が正しく設定されていることを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();

	auto* intVar = registry.FindVariableTyped<int32_t>(u8"test.int");
	ASSERT_NE(intVar, nullptr);
	EXPECT_EQ(intVar->GetValue(), 42);

	auto* floatVar = registry.FindVariableTyped<float>(u8"test.float");
	ASSERT_NE(floatVar, nullptr);
	EXPECT_FLOAT_EQ(floatVar->GetValue(), 3.14f);

	auto* boolVar = registry.FindVariableTyped<bool>(u8"test.bool");
	ASSERT_NE(boolVar, nullptr);
	EXPECT_TRUE(boolVar->GetValue());
}

TEST(ConsoleVariableTest, SetAndGetValue)
{
	// 値の設定と取得が正しく動作することを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();

	auto* intVar = registry.FindVariableTyped<int32_t>(u8"test.int");
	ASSERT_NE(intVar, nullptr);
	intVar->SetValue(100);
	EXPECT_EQ(intVar->GetValue(), 100);

	auto* floatVar = registry.FindVariableTyped<float>(u8"test.float");
	ASSERT_NE(floatVar, nullptr);
	floatVar->SetValue(2.718f);
	EXPECT_FLOAT_EQ(floatVar->GetValue(), 2.718f);

	auto* boolVar = registry.FindVariableTyped<bool>(u8"test.bool");
	ASSERT_NE(boolVar, nullptr);
	boolVar->SetValue(false);
	EXPECT_FALSE(boolVar->GetValue());
}

TEST(ConsoleVariableTest, DirectAccess)
{
	// AutoConsoleVariable経由で直接アクセスできることを確認
	// テストの独立性を保つため、明示的な値から開始
	GTestIntVariable.SetValue(100);
	EXPECT_EQ(GTestIntVariable.GetValue(), 100);

	GTestIntVariable.SetValue(200);
	EXPECT_EQ(GTestIntVariable.GetValue(), 200);

	// 暗黙の型変換が動作することを確認
	int32_t value = GTestIntVariable;
	EXPECT_EQ(value, 200);

	// 代入演算子が動作することを確認
	GTestIntVariable = 300;
	EXPECT_EQ(GTestIntVariable.GetValue(), 300);
}

TEST(ConsoleVariableTest, NonExistentVariable)
{
	// 存在しない変数を検索した場合にnullptrが返されることを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();

	auto* var = registry.FindVariable(u8"non.existent");
	EXPECT_EQ(var, nullptr);
}

TEST(ConsoleVariableTest, RegistryEnumeration)
{
	// レジストリに登録されているすべての変数を列挙できることを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();
	const auto& allVars = registry.GetAllVariables();

	// 最低限3つの変数が登録されているはず
	EXPECT_GE(allVars.size(), 3);

	// 特定の変数が含まれていることを確認
	EXPECT_NE(allVars.find(u8"test.int"), allVars.end());
	EXPECT_NE(allVars.find(u8"test.float"), allVars.end());
	EXPECT_NE(allVars.find(u8"test.bool"), allVars.end());
}
