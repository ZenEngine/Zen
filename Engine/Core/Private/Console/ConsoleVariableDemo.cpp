#include <ZnCore/Console/AutoConsoleVariable.h>
#include <ZnCore/Console/ConsoleVariableManager.h>
#include <iostream>

// グローバルスコープで定義
// これらの変数は、たとえどこからも参照されなくても、
// コンストラクタの副作用（登録処理）により削除されない
static zen::AutoConsoleVariable<int32_t> CVarDebugLevel(
	"debug.level",
	"デバッグレベル (0=無効, 1=基本, 2=詳細)",
	1
);

static zen::AutoConsoleVariable<float> CVarTimeScale(
	"game.timescale",
	"ゲーム時間のスケール",
	1.0f
);

static zen::AutoConsoleVariable<bool> CVarShowFPS(
	"display.showfps",
	"FPS表示の有効/無効",
	false
);

static zen::AutoConsoleVariable<std::string> CVarPlayerName(
	"player.name",
	"プレイヤー名",
	std::string("Player1")
);

// マクロを使用した定義例（リンカー最適化をより確実に防ぐ）
ZEN_DEFINE_CONSOLE_VARIABLE(int32_t, CVarMaxPlayers, "game.maxplayers", "最大プレイヤー数", 4);

namespace zen
{
	/**
	 * @brief コンソール変数のデモ関数
	 * 
	 * この関数は実際にはどこからも呼ばれなくても、
	 * 上記のコンソール変数はプログラム起動時に自動的に登録されます。
	 */
	void DemoConsoleVariables()
	{
		std::cout << "=== Console Variables Demo ===" << std::endl;
		
		// 登録されている変数を列挙
		auto& manager = ConsoleVariableManager::Get();
		const auto& variables = manager.GetAllVariables();
		
		std::cout << "Registered variables: " << variables.size() << std::endl;
		for (const auto& pair : variables)
		{
			std::cout << "  " << pair.first << " = " << pair.second->GetString()
					  << " (" << pair.second->GetHelp() << ")" << std::endl;
		}
		
		// 値を変更
		std::cout << "\n=== Changing values ===" << std::endl;
		CVarDebugLevel.SetValue(2);
		CVarTimeScale.SetValue(0.5f);
		CVarShowFPS.SetValue(true);
		
		// 変更後の値を表示
		auto* debugLevel = manager.FindVariable("debug.level");
		if (debugLevel)
		{
			std::cout << "debug.level = " << debugLevel->GetString() << std::endl;
		}
		
		auto* timeScale = manager.FindVariable("game.timescale");
		if (timeScale)
		{
			std::cout << "game.timescale = " << timeScale->GetString() << std::endl;
		}
		
		// 文字列から設定
		std::cout << "\n=== Setting from string ===" << std::endl;
		auto* showFPS = manager.FindVariable("display.showfps");
		if (showFPS)
		{
			showFPS->SetFromString("false");
			std::cout << "display.showfps = " << showFPS->GetString() << std::endl;
		}
	}
}
