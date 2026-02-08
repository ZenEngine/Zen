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

	auto* intVar = registry.FindVariable(u8"test.int");
	ASSERT_NE(intVar, nullptr);
	auto intValue = intVar->GetInt();
	ASSERT_TRUE(intValue.has_value());
	EXPECT_EQ(intValue.value(), 42);

	auto* floatVar = registry.FindVariable(u8"test.float");
	ASSERT_NE(floatVar, nullptr);
	auto floatValue = floatVar->GetFloat();
	ASSERT_TRUE(floatValue.has_value());
	EXPECT_FLOAT_EQ(floatValue.value(), 3.14f);

	auto* boolVar = registry.FindVariable(u8"test.bool");
	ASSERT_NE(boolVar, nullptr);
	auto boolValue = boolVar->GetBool();
	ASSERT_TRUE(boolValue.has_value());
	EXPECT_TRUE(boolValue.value());
}

TEST(ConsoleVariableTest, SetAndGetValue)
{
	// 値の設定と取得が正しく動作することを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();

	auto* intVar = registry.FindVariable(u8"test.int");
	ASSERT_NE(intVar, nullptr);
	intVar->SetInt(100);
	auto intValue = intVar->GetInt();
	ASSERT_TRUE(intValue.has_value());
	EXPECT_EQ(intValue.value(), 100);

	auto* floatVar = registry.FindVariable(u8"test.float");
	ASSERT_NE(floatVar, nullptr);
	floatVar->SetFloat(2.718f);
	auto floatValue = floatVar->GetFloat();
	ASSERT_TRUE(floatValue.has_value());
	EXPECT_FLOAT_EQ(floatValue.value(), 2.718f);

	auto* boolVar = registry.FindVariable(u8"test.bool");
	ASSERT_NE(boolVar, nullptr);
	boolVar->SetBool(false);
	auto boolValue = boolVar->GetBool();
	ASSERT_TRUE(boolValue.has_value());
	EXPECT_FALSE(boolValue.value());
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

// コマンドテスト用のグローバル変数
static int32_t GCommandExecuteCount = 0;

static void TestCommandFunction()
{
	GCommandExecuteCount++;
}

// 静的に登録されたコンソールコマンド
static AutoConsoleCommand GTestCommand(u8"test.command", TestCommandFunction, u8"Test console command");

TEST(ConsoleVariableTest, CommandAutoRegistration)
{
	// 自動登録されたコマンドがレジストリに存在することを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();
	
	auto* cmd = registry.FindVariable(u8"test.command");
	ASSERT_NE(cmd, nullptr);
	EXPECT_STREQ(reinterpret_cast<const char*>(cmd->GetName()), "test.command");
	EXPECT_EQ(cmd->GetType(), ConsoleVariableType::Command);
}

TEST(ConsoleVariableTest, CommandExecution)
{
	// コマンドの実行が正しく動作することを確認
	auto& registry = ConsoleVariableRegistry::GetInstance();
	
	auto* cmd = registry.FindVariable(u8"test.command");
	ASSERT_NE(cmd, nullptr);
	
	// コマンドがIConsoleCommandかチェック
	if (cmd->GetType() == ConsoleVariableType::Command)
	{
		// 実行前のカウントを記録
		int32_t countBefore = GCommandExecuteCount;
		
		// IConsoleCommandにキャスト（型が確認済みなので安全）
		auto* cmdInterface = static_cast<IConsoleCommand*>(cmd);
		cmdInterface->Execute();
		
		// 実行後にカウントが増えていることを確認
		EXPECT_EQ(GCommandExecuteCount, countBefore + 1);
	}
}

TEST(ConsoleVariableTest, DirectCommandAccess)
{
	// AutoConsoleCommand経由で直接実行できることを確認
	int32_t countBefore = GCommandExecuteCount;
	
	GTestCommand.Execute();
	
	EXPECT_EQ(GCommandExecuteCount, countBefore + 1);
}
