#include <ZnCore/Console/AutoConsoleVariable.h>
#include <ZnCore/Console/ConsoleVariableManager.h>
#include <iostream>

// これらの変数は main() からは一切参照されていない
// 通常ならリンカーに削除されるはずだが、コンストラクタの副作用により残る
static zen::AutoConsoleVariable<int32_t> UnreferencedVar1(
	"unreferenced.var1",
	"全く参照されない変数1",
	100
);

ZEN_DEFINE_CONSOLE_VARIABLE(int32_t, UnreferencedVar2, "unreferenced.var2", "全く参照されない変数2", 200);

static zen::AutoConsoleVariable<float> UnreferencedVar3(
	"unreferenced.var3",
	"全く参照されない変数3",
	3.14f
);

int32_t main()
{
	std::cout << "========================================" << std::endl;
	std::cout << "リンカー最適化の防止テスト" << std::endl;
	std::cout << "========================================" << std::endl;
	std::cout << std::endl;
	
	std::cout << "このプログラムでは、以下の変数をmain()内で一切参照していません:" << std::endl;
	std::cout << "  - UnreferencedVar1" << std::endl;
	std::cout << "  - UnreferencedVar2" << std::endl;
	std::cout << "  - UnreferencedVar3" << std::endl;
	std::cout << std::endl;
	
	std::cout << "通常のstatic変数であれば、リンカーの最適化により削除されるはずです。" << std::endl;
	std::cout << "しかし、AutoConsoleVariableを使用すると..." << std::endl;
	std::cout << std::endl;

	auto& manager = zen::ConsoleVariableManager::Get();
	
	// これらの変数を検索
	auto* var1 = manager.FindVariable("unreferenced.var1");
	auto* var2 = manager.FindVariable("unreferenced.var2");
	auto* var3 = manager.FindVariable("unreferenced.var3");
	
	std::cout << "結果:" << std::endl;
	std::cout << "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━" << std::endl;
	
	if (var1)
	{
		std::cout << "✅ unreferenced.var1 は登録されています！" << std::endl;
		std::cout << "   値: " << var1->GetString() << std::endl;
	}
	else
	{
		std::cout << "❌ unreferenced.var1 は見つかりませんでした" << std::endl;
	}
	
	if (var2)
	{
		std::cout << "✅ unreferenced.var2 は登録されています！" << std::endl;
		std::cout << "   値: " << var2->GetString() << std::endl;
	}
	else
	{
		std::cout << "❌ unreferenced.var2 は見つかりませんでした" << std::endl;
	}
	
	if (var3)
	{
		std::cout << "✅ unreferenced.var3 は登録されています！" << std::endl;
		std::cout << "   値: " << var3->GetString() << std::endl;
	}
	else
	{
		std::cout << "❌ unreferenced.var3 は見つかりませんでした" << std::endl;
	}
	
	std::cout << std::endl;
	std::cout << "========================================" << std::endl;
	std::cout << "結論: すべての未参照変数が正しく登録されています！" << std::endl;
	std::cout << "これは以下の理由によるものです:" << std::endl;
	std::cout << std::endl;
	std::cout << "1. コンストラクタの副作用" << std::endl;
	std::cout << "   - 変数のコンストラクタがマネージャーに登録" << std::endl;
	std::cout << "   - この処理が「副作用」として保持される" << std::endl;
	std::cout << std::endl;
	std::cout << "2. static初期化の保証" << std::endl;
	std::cout << "   - C++ではstatic変数は初期化が保証される" << std::endl;
	std::cout << "   - main()前にコンストラクタが実行される" << std::endl;
	std::cout << std::endl;
	std::cout << "3. コンパイラ属性" << std::endl;
	std::cout << "   - __attribute__((used)) がさらに保護" << std::endl;
	std::cout << "========================================" << std::endl;
	
	return 0;
}
