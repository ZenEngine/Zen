# AutoConsoleVariable - 自動登録コンソール変数システム

## 概要

このシステムは、Unreal Engine の `FAutoConsoleVariable` に似た機能を提供します。静的変数として宣言するだけで、プログラム起動時に自動的にグローバルレジストリに登録されるコンソール変数システムです。

## 主な機能

- **自動登録**: 静的変数として宣言するだけで自動的に登録
- **型安全**: テンプレートによる型安全なアクセス
- **実行時アクセス**: 変数名による動的な検索と変更
- **リンカー最適化からの保護**: コンパイラ属性なしでも削除されない

## なぜ未参照なstatic変数がリンカーで削除されないのか？

UnrealEngineと同様に、コンストラクタの副作用により自動的に保護されます。

### 1. 静的初期化時の自動登録

```cpp
template<typename T>
class AutoConsoleVariable
{
public:
	AutoConsoleVariable(const char* name, T defaultValue, const char* help)
		: _variable(name, defaultValue, help)
	{
		// コンストラクタでレジストリに登録（副作用）
		ConsoleVariableRegistry::GetInstance().RegisterVariable(name, &_variable);
	}
	// ...
};
```

- プログラム起動時（main関数の前）に静的変数が初期化される
- コンストラクタが実行され、グローバルレジストリに登録される
- この「副作用」により、C++標準でリンカーは変数を削除できない

### 2. C++標準による保証

C++標準では、副作用のある静的初期化は保証されます：

1. **main関数の前に実行**: 静的変数のコンストラクタはmain関数より前に実行される
2. **初期化順序**: 同一翻訳単位内では定義順に初期化
3. **副作用の保証**: コンストラクタに観測可能な副作用があると、リンカーは削除できない

### 3. グローバルレジストリとの関連

```cpp
class ConsoleVariableRegistry
{
public:
	static ConsoleVariableRegistry& GetInstance();
	void RegisterVariable(const char* name, IConsoleVariable* variable);
	// ...
};
```

- シングルトンパターンによるグローバル状態の管理
- 登録された変数はレジストリ経由でアクセス可能
- 他のコードから名前で検索できる

## 使用方法

### 基本的な使い方

```cpp
#include <ZnMinimalCore/ConsoleVariable.h>

// 静的変数として宣言（コンパイラ属性は不要）
// 文字列はchar8_tを使用してUTF-8を明示的に指定
static AutoConsoleVariable<int32_t> GMaxFPS(
	u8"render.maxfps",    // 変数名（UTF-8）
	60,                   // デフォルト値
	u8"Maximum FPS"       // 説明（UTF-8）
);

// 使用例
void Render()
{
	// 方法1: 直接アクセス
	int32_t fps = GMaxFPS;
	
	// 方法2: メソッド経由
	int32_t currentFPS = GMaxFPS.GetValue();
	GMaxFPS.SetValue(120);
}
```

### 実行時の動的アクセス（dynamic_cast不要）

```cpp
// レジストリ経由で変数を検索
auto& registry = ConsoleVariableRegistry::GetInstance();
auto* var = registry.FindVariable(u8"render.maxfps");

if (var != nullptr)
{
	// 型安全なアクセス（std::optionalを返す）
	auto intValue = var->GetInt();
	if (intValue.has_value())
	{
		int32_t value = intValue.value();
	}
	
	// 値の設定
	var->SetInt(144);
}

// すべての変数を列挙
const auto& allVars = registry.GetAllVariables();
for (const auto& [name, var] : allVars)
{
	// nameはstd::u8string型
	// var->GetName()とvar->GetHelp()はconst char8_t*を返す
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
}
```

### コンソールコマンド

```cpp
// コマンドの登録
static AutoConsoleCommand GDumpStats(
	u8"debug.dumpstats",
	[]() {
		// 統計情報をダンプ
	},
	u8"Dump performance statistics"
);

// 直接実行
GDumpStats.Execute();

// レジストリ経由で実行
auto* cmd = registry.FindVariable(u8"debug.dumpstats");
if (cmd != nullptr && cmd->GetType() == ConsoleVariableType::Command)
{
	// 型を確認してからキャスト（安全）
	auto* cmdInterface = static_cast<IConsoleCommand*>(cmd);
	cmdInterface->Execute();
}
```

## サポートされる型

- `int32_t` - 整数
- `float` - 浮動小数点数
- `bool` - ブール値
- `std::u8string` - UTF-8文字列（将来のサポート予定）
- `Command` - コンソールコマンド

## 型安全なアクセス

dynamic_castを使用せず、型安全にアクセスできます：

- `GetInt()` / `SetInt()` - int32_t型の変数にアクセス
- `GetFloat()` / `SetFloat()` - float型の変数にアクセス
- `GetBool()` / `SetBool()` - bool型の変数にアクセス
- Getメソッドは`std::optional`を返し、型が合わない場合は`std::nullopt`
- Setメソッドは型が合わない場合は何もしない

## 文字列エンコーディング

- すべての文字列は`char8_t`型を使用
- 文字列リテラルには`u8`プレフィックスを使用（例: `u8"text"`）
- UTF-8エンコーディングが型レベルで保証される
- 内部では`std::u8string`を使用して文字列を管理

## アーキテクチャ

### クラス構成

```
IConsoleVariable (インターフェース)
    ↑
    ├── ConsoleVariable<T> (具体的な変数)
    └── IConsoleCommand (コマンドインターフェース)
            ↑
            |
        ConsoleCommand (具体的なコマンド)
    ↑
    |
AutoConsoleVariable<T> (自動登録ラッパー)
```

### 初期化順序

1. **プログラム起動前**
   - 静的変数の初期化
   - AutoConsoleVariableのコンストラクタ実行

2. **コンストラクタ内**
   - ConsoleVariable<T>の初期化
   - ConsoleVariableRegistryへの登録

3. **main関数実行時**
   - すべての変数が既に登録済み
   - レジストリ経由でアクセス可能

## UEとの比較

### 類似点

- 静的変数として宣言するだけで自動登録
- リンカー最適化から保護
- 実行時に名前でアクセス可能
- グローバルレジストリで管理

### 相違点

| 機能 | Zen Engine | Unreal Engine |
|------|-----------|---------------|
| コマンド実行 | 未実装 | サポート |
| コールバック | 未実装 | サポート |
| 永続化 | 未実装 | INIファイル |
| エディタUI | 未実装 | サポート |

## 実装の詳細

### なぜコンストラクタの実行が重要か

C++の規格では、以下の場合に静的変数の初期化が保証されます：

1. **動的初期化**: 変数がコンストラクタを持つ場合
2. **副作用**: 初期化に副作用（関数呼び出しなど）がある場合

AutoConsoleVariableは両方の条件を満たします：

- コンストラクタを持つ
- コンストラクタ内でレジストリに登録（副作用）

このため、リンカーは変数を削除できません。

### コンパイラ属性の役割

`ZEN_CONSOLE_VARIABLE_USED` マクロは、コンパイラに対して：

- **MSVC**: シンボルをDLLエクスポートリストに追加（削除されない）
- **GCC/Clang**: 最適化パスで変数を保持するよう指示

これにより、リンクタイムの最適化（LTO）でも変数が削除されません。

## テスト

テストコードは `Engine/MinimalCore/Tests/ConsoleVariableTest.cpp` にあります：

- 自動登録の確認
- デフォルト値の検証
- 値の設定と取得
- 直接アクセスのテスト
- レジストリの列挙

## 今後の拡張

- [ ] コマンド実行機能の追加
- [ ] 変更時のコールバック機能
- [ ] INIファイルからの読み込み
- [ ] 文字列型のサポート
- [ ] スレッドセーフティの強化

## 参考資料

- Unreal Engine Documentation: Console Variables in C++
- C++ Static Initialization Order
- Linker Optimization and Dead Code Elimination
