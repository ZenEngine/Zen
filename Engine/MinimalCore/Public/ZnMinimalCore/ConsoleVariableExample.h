#pragma once
#include <ZnMinimalCore/ConsoleVariable.h>

// ============================================================
// AutoConsoleVariable の使用例
// ============================================================
// 
// このファイルは、UEのFAutoConsoleVariableに似た機能の使用例を示します。
// 
// Q: なぜUEは未参照なstaticの変数なのにリンカーの最適化で消されないの？
// A: 静的初期化時の副作用により、リンカーが削除できません：
//
// 1. 静的初期化時の自動登録
//    - AutoConsoleVariableのコンストラクタが実行される
//    - プログラム起動時（main関数の前）にグローバルレジストリに登録される
//    - コンストラクタの副作用により、リンカーが削除できない
//
// 2. シングルトンレジストリとの関連
//    - ConsoleVariableRegistryはシングルトンパターンを使用
//    - 変数はレジストリ経由でアクセス可能
//    - レジストリへの参照により、間接的に使用されている状態
//
// 3. 観測可能な効果
//    - プログラムの動作に影響を与える副作用がある
//    - C++標準により、副作用のある初期化は保証される
//
// UnrealEngineも同じ原理を使用しており、コンパイラ属性は不要です。
//
// ============================================================

namespace zen::examples
{
	// 例1: 整数型のコンソール変数
	// コンストラクタの副作用（レジストリへの登録）により、
	// コンパイラ属性なしでもリンカーが削除しません。
	// 文字列はchar8_tを使用してUTF-8エンコーディングを明示します。
	static AutoConsoleVariable<int32_t> GMaxFPS(
		u8"render.maxfps",
		60,
		u8"Maximum frames per second"
	);

	// 例2: 浮動小数点型のコンソール変数
	static AutoConsoleVariable<float> GGamma(
		u8"render.gamma",
		2.2f,
		u8"Gamma correction value"
	);

	// 例3: ブール型のコンソール変数
	static AutoConsoleVariable<bool> GEnableVSync(
		u8"render.vsync",
		true,
		u8"Enable vertical synchronization"
	);

	// 例4: デバッグ用のコンソール変数
	static AutoConsoleVariable<bool> GShowDebugInfo(
		u8"debug.showinfo",
		false,
		u8"Show debug information overlay"
	);

	// 例5: コンソールコマンド
	static AutoConsoleCommand GDumpStats(
		u8"debug.dumpstats",
		[]() {
			// 統計情報をダンプする処理
			// この関数はコマンドが実行されたときに呼ばれる
		},
		u8"Dump performance statistics"
	);

	static AutoConsoleCommand GReloadConfig(
		u8"config.reload",
		[]() {
			// 設定をリロードする処理
		},
		u8"Reload configuration files"
	);

	// ============================================================
	// 使用例
	// ============================================================
	
	inline void ExampleUsage()
	{
		// 方法1: 直接変数を使用
		int32_t maxFPS = GMaxFPS; // 暗黙の型変換
		GMaxFPS = 30; // 代入演算子

		// 方法2: メソッドを使用
		int32_t currentFPS = GMaxFPS.GetValue();
		GMaxFPS.SetValue(120);

		// 方法3: レジストリ経由でアクセス（実行時に名前で検索）
		// dynamic_castを使わない型安全なアクセス
		auto& registry = ConsoleVariableRegistry::GetInstance();
		auto* fpsVar = registry.FindVariable(u8"render.maxfps");
		if (fpsVar != nullptr)
		{
			// GetInt/GetFloat/GetBoolメソッドを使用
			auto intValue = fpsVar->GetInt();
			if (intValue.has_value())
			{
				// 値が取得できた場合の処理
				int32_t value = intValue.value();
			}
			
			// 値の設定
			fpsVar->SetInt(144);
		}

		// 方法4: コマンドの実行
		GDumpStats.Execute(); // 直接実行

		// レジストリ経由でコマンドを実行
		auto* cmd = registry.FindVariable(u8"debug.dumpstats");
		if (cmd != nullptr && cmd->GetType() == ConsoleVariableType::Command)
		{
			// 型を確認してからキャスト
			auto* cmdInterface = static_cast<IConsoleCommand*>(cmd);
			cmdInterface->Execute();
		}

		// すべての変数を列挙
		const auto& allVars = registry.GetAllVariables();
		for (const auto& [name, var] : allVars)
		{
			// 各変数の情報を取得
			const char8_t* varName = var->GetName();
			const char8_t* help = var->GetHelp();
			ConsoleVariableType type = var->GetType();
			
			// 型に応じた処理
			if (type == ConsoleVariableType::Int)
			{
				auto value = var->GetInt();
				if (value.has_value())
				{
					// int値の処理
				}
			}
			else if (type == ConsoleVariableType::Command)
			{
				// コマンドの処理
			}
		}
	}

	// ============================================================
	// リンカー最適化の回避の仕組み
	// ============================================================
	//
	// 通常、以下のような未参照の静的変数はリンカーによって削除される可能性があります：
	//
	// static int32_t GUnusedVariable = 42; // 副作用なし → リンカーに削除される可能性
	//
	// しかし、AutoConsoleVariableは削除されません。その理由：
	//
	// 1. コンストラクタの副作用
	//    - 変数の初期化時にコンストラクタが実行される
	//    - コンストラクタ内でレジストリに登録（グローバル状態の変更）
	//    - 副作用があるため、C++標準によりリンカーが削除できない
	//
	// 2. 静的初期化の保証
	//    - C++標準では、副作用のある静的初期化は保証される
	//    - プログラム起動時（main関数の前）に実行される
	//    - コンストラクタがグローバルレジストリを変更する
	//
	// 3. 観測可能な効果
	//    - レジストリ経由で他のコードからアクセス可能
	//    - プログラムの動作に影響を与える
	//    - したがって、最適化で削除できない
	//
	// この仕組みにより、明示的に変数を参照しなくても、
	// プログラム起動時に自動的に登録され、実行時に名前でアクセス可能になります。
	//
	// UnrealEngineも同じ原理を使用しており、コンパイラ属性は不要です。
	// 副作用のある静的初期化は、C++標準により保証されています。
	//
	// ============================================================
}
