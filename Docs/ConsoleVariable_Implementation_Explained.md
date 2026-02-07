# AutoConsoleVariable 実装説明

## 問題の背景

ユーザーからの質問:
> UEのFAutoConsoleVariableのような機能を考えて。
> なぜUEは未参照なstaticの変数なのにリンカーの最適化で消されないの？普通未参だと消されるよね？

## 回答: リンカー最適化を回避する3つの仕組み

### 1. コンパイラ属性による保護

```cpp
// GCC/Clang
__attribute__((used))

// MSVC
__declspec(allocate(".cvar$a"))  // 特別なセクションに配置
```

これらの属性により、コンパイラとリンカーに「この変数を削除しないでください」と明示的に指示します。

#### なぜ機能するのか？

- **GCC/Clang**: `__attribute__((used))` はコンパイラに「この変数は使用されている」と伝える
  - リンカーの dead code elimination から保護される
  - 実際に参照されていなくてもシンボルテーブルに残る

- **MSVC**: `__declspec(allocate(".cvar$a"))` は特別なセクションに配置
  - セクション名 `.cvar$a` は任意（慣例的に `.text$` や `.data$` などを使用）
  - セクションに配置された変数はリンカーが削除しない
  - UEも同様の手法を使用

### 2. 静的初期化時の副作用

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

#### なぜ機能するのか？

C++の静的初期化の仕組み:

1. **main関数の前に実行**: 静的変数のコンストラクタはmain関数より前に実行される
2. **初期化順序**: 同一翻訳単位内では定義順に初期化
3. **副作用の保証**: コンストラクタに副作用があると、リンカーは変数を削除できない

```cpp
// プログラムの実行フロー
// 1. 静的変数の初期化（main関数の前）
static AutoConsoleVariable<int32_t> GMaxFPS("render.maxfps", 60, "Max FPS");
//    ↓ コンストラクタ実行
//    ↓ ConsoleVariableRegistry::GetInstance().RegisterVariable(...) 呼び出し
//    ↓ グローバルレジストリに登録

// 2. main関数開始
int main() {
    // この時点で、すべての変数が既に登録済み
}
```

### 3. シングルトンレジストリとの関連

```cpp
class ConsoleVariableRegistry
{
public:
    static ConsoleVariableRegistry& GetInstance()
    {
        static ConsoleVariableRegistry instance;
        return instance;
    }
    
    void RegisterVariable(const char* name, IConsoleVariable* variable)
    {
        _variables[name] = variable;
    }
    
private:
    std::unordered_map<std::string, IConsoleVariable*> _variables;
};
```

#### なぜ機能するのか？

1. **グローバル状態の変更**: レジストリへの登録はグローバル状態を変更する
2. **間接的な参照**: 他のコードからレジストリ経由でアクセス可能
3. **観測可能な効果**: プログラムの動作に影響を与える

```cpp
// 実行時の使用例
void SomeFunction()
{
    // レジストリ経由でアクセス（間接的な参照）
    auto& registry = ConsoleVariableRegistry::GetInstance();
    auto* var = registry.FindVariable("render.maxfps");
    if (var != nullptr) {
        // 変数が存在し、アクセス可能
    }
}
```

## 通常の未参照変数との比較

### 削除される例

```cpp
// この変数は未参照なので、リンカーに削除される可能性がある
static int32_t UnusedVariable = 42;
```

なぜ削除されるのか？
- 属性なし: リンカーは削除しても安全と判断
- 副作用なし: 初期化に観測可能な効果がない
- 参照なし: プログラムのどこからも使用されていない

### 削除されない例

```cpp
// この変数は削除されない
ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<int32_t> GMaxFPS(
    "render.maxfps", 60, "Max FPS"
);
```

なぜ削除されないのか？
- ✅ 属性あり: `ZEN_CONSOLE_VARIABLE_USED` で保護
- ✅ 副作用あり: コンストラクタがレジストリに登録
- ✅ 間接参照: レジストリ経由でアクセス可能

## UEの実装との類似点

Unreal Engineの実装も同様の原理を使用しています：

1. **コンパイラ属性**
   ```cpp
   // UE4/5の実装（簡略版）
   #if PLATFORM_WINDOWS
       #define CONSOLE_VARIABLE_USED __declspec(allocate(".cvar$a"))
   #else
       #define CONSOLE_VARIABLE_USED __attribute__((used))
   #endif
   ```

2. **静的初期化での自動登録**
   ```cpp
   // UE4/5の実装（簡略版）
   class FAutoConsoleVariable
   {
   public:
       FAutoConsoleVariable(const TCHAR* Name, int32 DefaultValue, const TCHAR* Help)
       {
           // IConsoleManager に登録
           IConsoleManager::Get().RegisterConsoleVariable(Name, ...);
       }
   };
   ```

3. **グローバルマネージャー**
   - UE: `IConsoleManager` シングルトン
   - Zen: `ConsoleVariableRegistry` シングルトン

## 実装の詳細

### ファイル構成

```
Engine/MinimalCore/
├── Public/ZnMinimalCore/
│   ├── ConsoleVariable.h          # メインヘッダ
│   └── ConsoleVariableExample.h   # 使用例
├── Private/
│   └── ConsoleVariable.cpp        # 実装
└── Tests/
    └── ConsoleVariableTest.cpp    # 単体テスト
```

### 使用方法

```cpp
#include <ZnMinimalCore/ConsoleVariable.h>

// 静的変数として宣言（ファイルスコープまたは無名名前空間）
ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<int32_t> GMaxFPS(
    "render.maxfps",    // 変数名
    60,                 // デフォルト値
    "Maximum FPS"       // 説明
);

// 使用
void Update()
{
    // 方法1: 直接アクセス
    int32_t maxFPS = GMaxFPS;
    
    // 方法2: メソッド経由
    GMaxFPS.SetValue(120);
    
    // 方法3: レジストリ経由（実行時に名前で検索）
    auto& registry = ConsoleVariableRegistry::GetInstance();
    auto* var = registry.FindVariableTyped<int32_t>("render.maxfps");
    if (var != nullptr) {
        var->SetValue(144);
    }
}
```

## まとめ

UEが未参照なstatic変数をリンカーが削除しない理由:

1. **コンパイラ属性**: リンカーに「削除するな」と明示的に指示
2. **静的初期化の副作用**: コンストラクタでグローバル状態を変更
3. **間接的な参照**: レジストリ経由でアクセス可能

この3つの仕組みが組み合わさることで、明示的に変数を参照しなくても、
プログラム起動時に自動的に登録され、実行時に名前でアクセス可能になります。

これはC++の静的初期化とリンカーの動作を巧みに利用した実装パターンです。
