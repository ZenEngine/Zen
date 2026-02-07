# コンソール変数システム

UEのFAutoConsoleVariableに似た自動登録コンソール変数システムです。

## 概要

このシステムは、以下の特徴を持っています：

1. **自動登録**: static変数として宣言するだけで、プログラム起動時に自動的に登録される
2. **型安全**: テンプレートを使用して型安全に値を管理
3. **リンカー最適化に対する耐性**: 未参照でも削除されない仕組み

## なぜ未参照のstatic変数でもリンカーに削除されないのか？

### 1. コンストラクタの副作用

```cpp
AutoConsoleVariable(const char* name, const char* help, const T& defaultValue)
    : _variable(name, help, defaultValue)
{
    // コンストラクタで登録処理を実行
    // この副作用により、リンカーはこの変数を削除できない
    ConsoleVariableManager::Get().RegisterVariable(&_variable);
}
```

グローバル/static変数のコンストラクタは、プログラム起動時（main関数実行前）に必ず実行されます。
コンストラクタ内で実行される登録処理は「副作用」となり、リンカーはこの副作用を保持する必要があるため、
変数を削除することができません。

### 2. コンパイラ/リンカー属性の使用

さらに確実にするため、プラットフォーム固有の属性を使用できます：

#### GCC/Clang
```cpp
static AutoConsoleVariable<int32_t> CVarDebug("debug.level", "説明", 1) __attribute__((used));
```

`__attribute__((used))`は、コンパイラに対して「この変数は使用されている」と明示的に伝えます。

#### MSVC
```cpp
#pragma comment(linker, "/include:CVarDebug")
```

MSVCでは`/include`リンカーオプションを使用して、明示的にシンボルを含めるよう指示できます。

### 3. Meyers Singleton パターン

ConsoleVariableManagerはMeyers Singletonパターンを使用しています：

```cpp
ConsoleVariableManager& ConsoleVariableManager::Get()
{
    static ConsoleVariableManager instance;
    return instance;
}
```

これにより、初回アクセス時に確実に初期化され、スレッドセーフな実装となります（C++11以降）。

## 使用方法

### 基本的な使用

```cpp
#include <ZnCore/Console/AutoConsoleVariable.h>

// グローバルスコープまたはnamespaceスコープで定義
static zen::AutoConsoleVariable<int32_t> CVarDebugLevel(
    "debug.level",           // 変数名
    "デバッグレベル",        // 説明
    1                        // デフォルト値
);

// 使用
int32_t level = CVarDebugLevel.GetValue();
CVarDebugLevel.SetValue(2);
```

### マクロを使用した定義

より確実にリンカー最適化を防ぐには、マクロを使用します：

```cpp
ZEN_DEFINE_CONSOLE_VARIABLE(int32_t, CVarMaxPlayers, "game.maxplayers", "最大プレイヤー数", 4);
```

### サポートされる型

- `int32_t`
- `float`
- `bool`
- `std::string`

### 変数の検索と操作

```cpp
#include <ZnCore/Console/ConsoleVariableManager.h>

auto& manager = zen::ConsoleVariableManager::Get();

// 名前で検索
auto* var = manager.FindVariable("debug.level");
if (var)
{
    // 文字列として取得
    std::string value = var->GetString();
    
    // 文字列から設定
    var->SetFromString("2");
}

// すべての変数を列挙
const auto& allVars = manager.GetAllVariables();
for (const auto& pair : allVars)
{
    std::cout << pair.first << " = " << pair.second->GetString() << std::endl;
}
```

### コールバックの設定

値が変更されたときに通知を受け取ることができます：

```cpp
CVarDebugLevel->SetOnChangedCallback([](const int32_t& newValue) {
    std::cout << "Debug level changed to: " << newValue << std::endl;
});
```

## 実装の詳細

### ファイル構成

- `ConsoleVariable.h` - 基底インターフェースと型付き変数テンプレート
- `ConsoleVariableManager.h/cpp` - 変数管理クラス
- `AutoConsoleVariable.h` - 自動登録ヘルパー
- `ConsoleVariable.cpp` - テンプレート特殊化の実装

### 設計パターン

1. **Template Method パターン**: IConsoleVariableを基底として、型ごとの実装をTConsoleVariableで提供
2. **Singleton パターン**: ConsoleVariableManagerはMeyers Singletonを使用
3. **RAII パターン**: AutoConsoleVariableはコンストラクタで登録、デストラクタで後処理を行う

## 注意事項

1. **グローバル変数の初期化順序**: 異なる翻訳単位間のグローバル変数の初期化順序は未定義です。
   そのため、ある変数が別の変数に依存する場合は注意が必要です。

2. **スレッドセーフ**: ConsoleVariableManagerへのアクセスはスレッドセーフですが、
   個々の変数への同時アクセスは保護されていません。必要に応じてミューテックスを追加してください。

3. **リンク時最適化(LTO)**: 積極的なLTOが有効な場合、追加の対策が必要になる可能性があります。
   その場合はマクロ定義を使用してください。

## UEとの違い

- UEは独自のモジュールシステムとリフレクションシステムを持っており、より高度な機能を提供しています
- このシステムはシンプルで軽量な実装に焦点を当てています
- UEのようなエディタ統合やシリアライゼーション機能は含まれていません
