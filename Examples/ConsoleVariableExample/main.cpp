#include <ZnCore/Console/AutoConsoleVariable.h>
#include <ZnCore/Console/ConsoleVariableManager.h>
#include <iostream>

// =========================================
// グローバルスコープでコンソール変数を定義
// =========================================

// 通常の定義方法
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

// マクロを使用した定義（リンカー最適化をより確実に防ぐ）
ZEN_DEFINE_CONSOLE_VARIABLE(int32_t, CVarMaxPlayers, "game.maxplayers", "最大プレイヤー数", 4);
ZEN_DEFINE_CONSOLE_VARIABLE(float, CVarVolume, "audio.volume", "音量 (0.0-1.0)", 0.8f);

// =========================================
// メイン関数
// =========================================

int32_t main()
{
	std::cout << "╔═══════════════════════════════════════════════════════╗" << std::endl;
	std::cout << "║   Zenエンジン - コンソール変数システムのデモ         ║" << std::endl;
	std::cout << "╚═══════════════════════════════════════════════════════╝" << std::endl;
	std::cout << std::endl;

	// =========================================
	// 1. 自動登録の確認
	// =========================================
	std::cout << "【1】自動登録されたコンソール変数の一覧" << std::endl;
	std::cout << "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━" << std::endl;
	
	auto& manager = zen::ConsoleVariableManager::Get();
	const auto& allVars = manager.GetAllVariables();
	
	std::cout << "登録されている変数数: " << allVars.size() << std::endl;
	std::cout << std::endl;
	
	for (const auto& pair : allVars)
	{
		std::cout << "  📌 " << pair.first << std::endl;
		std::cout << "     値: " << pair.second->GetString() << std::endl;
		std::cout << "     説明: " << pair.second->GetHelp() << std::endl;
		std::cout << std::endl;
	}

	// =========================================
	// 2. 値の取得と設定
	// =========================================
	std::cout << "【2】値の取得と設定" << std::endl;
	std::cout << "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━" << std::endl;
	
	// 直接アクセス
	std::cout << "デバッグレベル（現在）: " << CVarDebugLevel.GetValue() << std::endl;
	CVarDebugLevel.SetValue(2);
	std::cout << "デバッグレベル（変更後）: " << CVarDebugLevel.GetValue() << std::endl;
	std::cout << std::endl;

	// マネージャー経由でのアクセス
	auto* timeScale = manager.FindVariable("game.timescale");
	if (timeScale)
	{
		std::cout << "ゲームタイムスケール（現在）: " << timeScale->GetString() << std::endl;
		timeScale->SetFromString("0.5");
		std::cout << "ゲームタイムスケール（変更後）: " << timeScale->GetString() << std::endl;
	}
	std::cout << std::endl;

	// =========================================
	// 3. コールバックの設定
	// =========================================
	std::cout << "【3】変更コールバックの設定" << std::endl;
	std::cout << "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━" << std::endl;
	
	CVarVolume->SetOnChangedCallback([](const float& newValue) {
		std::cout << "  🔔 音量が変更されました: " << newValue << std::endl;
	});
	
	std::cout << "音量を変更します..." << std::endl;
	CVarVolume.SetValue(0.5f);
	CVarVolume.SetValue(1.0f);
	std::cout << std::endl;

	// =========================================
	// 4. 型安全性のデモ
	// =========================================
	std::cout << "【4】型安全性のデモ" << std::endl;
	std::cout << "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━" << std::endl;
	
	// bool型の変数
	std::cout << "FPS表示（現在）: " << (CVarShowFPS.GetValue() ? "有効" : "無効") << std::endl;
	CVarShowFPS.SetValue(true);
	std::cout << "FPS表示（変更後）: " << (CVarShowFPS.GetValue() ? "有効" : "無効") << std::endl;
	std::cout << std::endl;

	// string型の変数
	std::cout << "プレイヤー名（現在）: " << CVarPlayerName.GetValue() << std::endl;
	CVarPlayerName.SetValue("Zenエンジンユーザー");
	std::cout << "プレイヤー名（変更後）: " << CVarPlayerName.GetValue() << std::endl;
	std::cout << std::endl;

	// =========================================
	// 5. リンカー最適化について
	// =========================================
	std::cout << "【5】リンカー最適化について" << std::endl;
	std::cout << "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━" << std::endl;
	std::cout << "このプログラムでは、main関数内で直接参照していない変数も" << std::endl;
	std::cout << "正しく登録されています。これは以下の仕組みによるものです:" << std::endl;
	std::cout << std::endl;
	std::cout << "1️⃣  コンストラクタの副作用" << std::endl;
	std::cout << "   AutoConsoleVariableのコンストラクタは変数を自動登録します。" << std::endl;
	std::cout << "   この副作用により、リンカーは変数を削除できません。" << std::endl;
	std::cout << std::endl;
	std::cout << "2️⃣  グローバル変数の初期化" << std::endl;
	std::cout << "   グローバル/static変数はmain関数実行前に初期化されます。" << std::endl;
	std::cout << "   この時点でコンストラクタが実行され、登録が完了します。" << std::endl;
	std::cout << std::endl;
	std::cout << "3️⃣  プラットフォーム固有の属性" << std::endl;
	std::cout << "   __attribute__((used)) や #pragma comment により、" << std::endl;
	std::cout << "   さらに確実にリンカー最適化を防ぐことができます。" << std::endl;
	std::cout << std::endl;

	// =========================================
	// まとめ
	// =========================================
	std::cout << "╔═══════════════════════════════════════════════════════╗" << std::endl;
	std::cout << "║   デモ終了 - すべての機能が正常に動作しています      ║" << std::endl;
	std::cout << "╚═══════════════════════════════════════════════════════╝" << std::endl;

	return 0;
}
