#pragma once
#include <ZnMinimalCore/ConsoleVariable.h>

// ============================================================
// AutoConsoleVariable の使用例
// ============================================================
// 
// このファイルは、UEのFAutoConsoleVariableに似た機能の使用例を示します。
// 
// Q: なぜUEは未参照なstaticの変数なのにリンカーの最適化で消されないの？
// A: 以下の理由により、静的変数が最適化されません：
//
// 1. コンパイラ属性の使用
//    - MSVC: __declspec(dllexport) を使用
//    - GCC/Clang: __attribute__((used)) を使用
//    これらの属性により、変数が未使用でもシンボルが保持されます。
//
// 2. 静的初期化時の自動登録
//    - AutoConsoleVariableのコンストラクタが実行される
//    - プログラム起動時にグローバルレジストリに登録される
//    - コンストラクタの副作用により、リンカーが削除できない
//
// 3. シングルトンレジストリとの関連
//    - ConsoleVariableRegistryはシングルトンパターンを使用
//    - 変数はレジストリ経由でアクセス可能
//    - レジストリへの参照により、間接的に使用されている状態
//
// ============================================================

namespace zen::examples
{
	// 例1: 整数型のコンソール変数
	// 通常、未参照な静的変数はリンカーの最適化で削除されますが、
	// ZEN_CONSOLE_VARIABLE_USED 属性により削除されません。
	ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<int32_t> GMaxFPS(
		"render.maxfps",
		60,
		"Maximum frames per second"
	);

	// 例2: 浮動小数点型のコンソール変数
	ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<float> GGamma(
		"render.gamma",
		2.2f,
		"Gamma correction value"
	);

	// 例3: ブール型のコンソール変数
	ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<bool> GEnableVSync(
		"render.vsync",
		true,
		"Enable vertical synchronization"
	);

	// 例4: デバッグ用のコンソール変数
	ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<bool> GShowDebugInfo(
		"debug.showinfo",
		false,
		"Show debug information overlay"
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
		auto& registry = ConsoleVariableRegistry::GetInstance();
		auto* fpsVar = registry.FindVariableTyped<int32_t>("render.maxfps");
		if (fpsVar != nullptr)
		{
			int32_t value = fpsVar->GetValue();
			fpsVar->SetValue(144);
		}

		// すべての変数を列挙
		const auto& allVars = registry.GetAllVariables();
		for (const auto& [name, var] : allVars)
		{
			// 各変数の情報を取得
			const char* varName = var->GetName();
			const char* help = var->GetHelp();
			ConsoleVariableType type = var->GetType();
		}
	}

	// ============================================================
	// リンカー最適化の回避の仕組み
	// ============================================================
	//
	// 通常、以下のような未参照の静的変数はリンカーによって削除されます：
	//
	// static int32_t GUnusedVariable = 42; // リンカーに削除される可能性がある
	//
	// しかし、AutoConsoleVariableは以下の理由で削除されません：
	//
	// 1. ZEN_CONSOLE_VARIABLE_USED マクロ
	//    - コンパイラに「この変数を削除しないでください」と指示
	//    - リンカーの最適化から保護
	//
	// 2. コンストラクタの実行
	//    - 変数の初期化時にコンストラクタが実行される
	//    - コンストラクタ内でレジストリに登録
	//    - 副作用があるため、リンカーが削除できない
	//
	// 3. グローバルレジストリへの参照
	//    - ConsoleVariableRegistry::GetInstance() の呼び出し
	//    - シングルトンパターンによるグローバル状態の変更
	//    - 他のコードからレジストリ経由でアクセス可能
	//
	// この仕組みにより、明示的に変数を参照しなくても、
	// プログラム起動時に自動的に登録され、実行時に名前でアクセス可能になります。
	//
	// これはUEのFAutoConsoleVariableと同じ原理です。
	//
	// ============================================================
}
