#include <ZnCore/Console/AutoConsoleVariable.h>
#include <ZnCore/Console/ConsoleVariableManager.h>
#include <gtest/gtest.h>

// テスト用のコンソール変数
// これらは未参照でもリンカーに削除されない
static zen::AutoConsoleVariable<int32_t> TestCVarInt(
	"test.int",
	"Test integer variable",
	42
);

static zen::AutoConsoleVariable<float> TestCVarFloat(
	"test.float",
	"Test float variable",
	3.14f
);

static zen::AutoConsoleVariable<bool> TestCVarBool(
	"test.bool",
	"Test boolean variable",
	true
);

static zen::AutoConsoleVariable<std::string> TestCVarString(
	"test.string",
	"Test string variable",
	std::string("hello")
);

// マクロを使用した定義
ZEN_DEFINE_CONSOLE_VARIABLE(int32_t, TestCVarMacro, "test.macro", "Test macro variable", 99);

/**
 * @brief コンソール変数マネージャーのテスト
 */
TEST(ConsoleVariableTest, ManagerSingleton)
{
	// シングルトンが取得できることを確認
	auto& manager1 = zen::ConsoleVariableManager::Get();
	auto& manager2 = zen::ConsoleVariableManager::Get();
	
	// 同じインスタンスであることを確認
	EXPECT_EQ(&manager1, &manager2);
}

/**
 * @brief コンソール変数の自動登録テスト
 */
TEST(ConsoleVariableTest, AutoRegistration)
{
	auto& manager = zen::ConsoleVariableManager::Get();
	
	// 登録された変数が見つかることを確認
	EXPECT_NE(manager.FindVariable("test.int"), nullptr);
	EXPECT_NE(manager.FindVariable("test.float"), nullptr);
	EXPECT_NE(manager.FindVariable("test.bool"), nullptr);
	EXPECT_NE(manager.FindVariable("test.string"), nullptr);
	EXPECT_NE(manager.FindVariable("test.macro"), nullptr);
	
	// 登録されていない変数はnullptrを返すことを確認
	EXPECT_EQ(manager.FindVariable("not.exist"), nullptr);
}

/**
 * @brief int32_t型変数のテスト
 */
TEST(ConsoleVariableTest, IntVariable)
{
	// デフォルト値の確認
	EXPECT_EQ(TestCVarInt.GetValue(), 42);
	
	// 値の設定と取得
	TestCVarInt.SetValue(100);
	EXPECT_EQ(TestCVarInt.GetValue(), 100);
	
	// マネージャー経由でのアクセス
	auto& manager = zen::ConsoleVariableManager::Get();
	auto* var = manager.FindVariable("test.int");
	ASSERT_NE(var, nullptr);
	
	// 文字列としての取得
	EXPECT_EQ(var->GetString(), "100");
	
	// 文字列からの設定
	var->SetFromString("200");
	EXPECT_EQ(TestCVarInt.GetValue(), 200);
}

/**
 * @brief float型変数のテスト
 */
TEST(ConsoleVariableTest, FloatVariable)
{
	// デフォルト値の確認
	EXPECT_FLOAT_EQ(TestCVarFloat.GetValue(), 3.14f);
	
	// 値の設定と取得
	TestCVarFloat.SetValue(2.71f);
	EXPECT_FLOAT_EQ(TestCVarFloat.GetValue(), 2.71f);
	
	// マネージャー経由での文字列設定
	auto& manager = zen::ConsoleVariableManager::Get();
	auto* var = manager.FindVariable("test.float");
	ASSERT_NE(var, nullptr);
	
	var->SetFromString("1.5");
	EXPECT_FLOAT_EQ(TestCVarFloat.GetValue(), 1.5f);
}

/**
 * @brief bool型変数のテスト
 */
TEST(ConsoleVariableTest, BoolVariable)
{
	// デフォルト値の確認
	EXPECT_TRUE(TestCVarBool.GetValue());
	
	// 値の設定と取得
	TestCVarBool.SetValue(false);
	EXPECT_FALSE(TestCVarBool.GetValue());
	
	// マネージャー経由での文字列設定
	auto& manager = zen::ConsoleVariableManager::Get();
	auto* var = manager.FindVariable("test.bool");
	ASSERT_NE(var, nullptr);
	
	// "true"からの設定
	var->SetFromString("true");
	EXPECT_TRUE(TestCVarBool.GetValue());
	EXPECT_EQ(var->GetString(), "true");
	
	// "1"からの設定
	var->SetFromString("1");
	EXPECT_TRUE(TestCVarBool.GetValue());
	
	// "false"からの設定
	var->SetFromString("false");
	EXPECT_FALSE(TestCVarBool.GetValue());
	EXPECT_EQ(var->GetString(), "false");
	
	// "0"からの設定
	var->SetFromString("0");
	EXPECT_FALSE(TestCVarBool.GetValue());
}

/**
 * @brief string型変数のテスト
 */
TEST(ConsoleVariableTest, StringVariable)
{
	// デフォルト値の確認
	EXPECT_EQ(TestCVarString.GetValue(), "hello");
	
	// 値の設定と取得
	TestCVarString.SetValue("world");
	EXPECT_EQ(TestCVarString.GetValue(), "world");
	
	// マネージャー経由での文字列設定
	auto& manager = zen::ConsoleVariableManager::Get();
	auto* var = manager.FindVariable("test.string");
	ASSERT_NE(var, nullptr);
	
	var->SetFromString("test");
	EXPECT_EQ(TestCVarString.GetValue(), "test");
	EXPECT_EQ(var->GetString(), "test");
}

/**
 * @brief マクロ定義変数のテスト
 */
TEST(ConsoleVariableTest, MacroDefinedVariable)
{
	// マクロで定義された変数が登録されていることを確認
	EXPECT_EQ(TestCVarMacro.GetValue(), 99);
	
	auto& manager = zen::ConsoleVariableManager::Get();
	auto* var = manager.FindVariable("test.macro");
	ASSERT_NE(var, nullptr);
	EXPECT_EQ(var->GetString(), "99");
}

/**
 * @brief コールバックのテスト
 */
TEST(ConsoleVariableTest, OnChangedCallback)
{
	int32_t callbackValue = 0;
	int32_t callCount = 0;
	
	// コールバックを設定
	TestCVarInt->SetOnChangedCallback([&](const int32_t& newValue) {
		callbackValue = newValue;
		callCount++;
	});
	
	// 値を変更
	TestCVarInt.SetValue(777);
	
	// コールバックが呼ばれたことを確認
	EXPECT_EQ(callbackValue, 777);
	EXPECT_EQ(callCount, 1);
	
	// 再度変更
	TestCVarInt.SetValue(888);
	EXPECT_EQ(callbackValue, 888);
	EXPECT_EQ(callCount, 2);
}

/**
 * @brief すべての変数の列挙テスト
 */
TEST(ConsoleVariableTest, EnumerateAllVariables)
{
	auto& manager = zen::ConsoleVariableManager::Get();
	const auto& allVars = manager.GetAllVariables();
	
	// 少なくともテスト用の変数が登録されていることを確認
	EXPECT_GE(allVars.size(), 5u);
	
	// すべての変数にアクセスできることを確認
	for (const auto& pair : allVars)
	{
		EXPECT_NE(pair.first.c_str(), nullptr);
		EXPECT_NE(pair.second, nullptr);
		EXPECT_NE(pair.second->GetName(), nullptr);
		EXPECT_NE(pair.second->GetHelp(), nullptr);
	}
}
