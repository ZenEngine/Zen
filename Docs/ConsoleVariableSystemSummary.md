# Console Variable System - Implementation Summary

## 概要

UnrealEngine（UE）のFAutoConsoleVariableに似た、自動登録コンソール変数システムをZenエンジンに実装しました。

## 核心的な問題と解決策

### 問題: なぜUEの未参照static変数はリンカーに削除されないのか？

**答え: コンストラクタの副作用により削除できない**

```cpp
// このstatic変数はmain()で一切参照されていない
static AutoConsoleVariable<int32_t> g_CVarDebug("debug.level", "説明", 1);

int main() {
    // g_CVarDebugを直接使用しない
    // でもマネージャーには登録されている！
    auto* var = ConsoleVariableManager::Get().FindVariable("debug.level");
    // var != nullptr
}
```

### 3つの保護メカニズム

#### 1. コンストラクタの副作用（最も重要）

```cpp
AutoConsoleVariable(...) {
    // この登録処理が「副作用」
    // リンカーはこの副作用を保持しなければならない
    ConsoleVariableManager::Get().RegisterVariable(&_variable);
}
```

C++の規格により、グローバル/static変数のコンストラクタは**main()実行前**に必ず実行されます。
コンストラクタ内で外部関数を呼び出すことは**副作用**であり、リンカーはこれを削除できません。

#### 2. C++言語仕様による保証

```
プログラムの実行順序:
1. グローバル/static変数のコンストラクタ実行 ← ここで登録
2. main()関数実行
3. main()関数終了
4. グローバル/static変数のデストラクタ実行
```

これはC++標準の保証であり、最適化によって変更できません。

#### 3. プラットフォーム固有の属性（追加保護）

```cpp
// GCC/Clang
__attribute__((used)) static AutoConsoleVariable<int32_t> g_CVarDebug(...);

// MSVC
#pragma comment(linker, "/include:g_CVarDebug")
static AutoConsoleVariable<int32_t> g_CVarDebug(...);
```

これらの属性により、コンパイラ/リンカーに対して明示的に「この変数は使用されている」と宣言します。

## 実装の特徴

### 1. 型安全

```cpp
// テンプレートで型安全に管理
static AutoConsoleVariable<int32_t> CVarInt("name", "help", 42);
static AutoConsoleVariable<float> CVarFloat("name", "help", 3.14f);
static AutoConsoleVariable<bool> CVarBool("name", "help", true);
static AutoConsoleVariable<std::string> CVarString("name", "help", "text");
```

### 2. 自動登録

```cpp
// 定義するだけで自動的に登録される
static AutoConsoleVariable<int32_t> CVarDebug("debug.level", "説明", 1);
// → main()実行前に自動登録完了
```

### 3. 簡単なアクセス

```cpp
// 直接アクセス
int32_t level = CVarDebug.GetValue();
CVarDebug.SetValue(2);

// マネージャー経由
auto* var = ConsoleVariableManager::Get().FindVariable("debug.level");
if (var) {
    std::string value = var->GetString();
    var->SetFromString("2");
}
```

### 4. コールバック

```cpp
CVarDebug->SetOnChangedCallback([](const int32_t& newValue) {
    std::cout << "Value changed to: " << newValue << std::endl;
});
```

## テスト結果

### ユニットテスト: 9/9 成功 ✅

```
[  PASSED  ] 9 tests
- ManagerSingleton
- AutoRegistration
- IntVariable
- FloatVariable
- BoolVariable
- StringVariable
- MacroDefinedVariable
- OnChangedCallback
- EnumerateAllVariables
```

### リンカー最適化防止テスト: 成功 ✅

```
✅ unreferenced.var1 は登録されています！ (値: 100)
✅ unreferenced.var2 は登録されています！ (値: 200)
✅ unreferenced.var3 は登録されています！ (値: 3.140000)
```

main()で一切参照していない3つの変数が、すべて正しく登録されています。

### デモプログラム: 成功 ✅

6つの異なる型のコンソール変数が正常に動作：
- int32_t型: debug.level, game.maxplayers
- float型: game.timescale, audio.volume
- bool型: display.showfps
- string型: player.name

## 使用例

### 基本的な使用

```cpp
// グローバルスコープで定義
static zen::AutoConsoleVariable<int32_t> CVarDebugLevel(
    "debug.level",           // 変数名
    "デバッグレベル",        // 説明
    1                        // デフォルト値
);

// どこからでもアクセス可能
void SomeFunction() {
    if (CVarDebugLevel.GetValue() >= 2) {
        // 詳細デバッグ
    }
}
```

### マクロを使用した定義

```cpp
// リンカー最適化をより確実に防ぐ
ZEN_DEFINE_CONSOLE_VARIABLE(int32_t, CVarMaxPlayers, 
    "game.maxplayers", "最大プレイヤー数", 4);
```

### 動的アクセス

```cpp
void SetVariableFromString(const char* name, const char* value) {
    auto& manager = zen::ConsoleVariableManager::Get();
    auto* var = manager.FindVariable(name);
    if (var) {
        var->SetFromString(value);
    }
}
```

## 実装ファイル

### コア実装
- `Engine/Core/Public/ZnCore/Console/ConsoleVariable.h`
- `Engine/Core/Public/ZnCore/Console/ConsoleVariableManager.h`
- `Engine/Core/Public/ZnCore/Console/AutoConsoleVariable.h`
- `Engine/Core/Private/Console/ConsoleVariable.cpp`
- `Engine/Core/Private/Console/ConsoleVariableManager.cpp`

### テスト
- `Tests/CoreTests/ConsoleVariableTests.cpp`

### 例
- `Examples/ConsoleVariableExample/main.cpp`
- `Examples/ConsoleVariableExample/linker_optimization_test.cpp`

### ドキュメント
- `Engine/Core/Public/ZnCore/Console/README.md` - 使用方法
- `Docs/ConsoleVariableSystemDetails.md` - 詳細な理論説明

## 技術的なハイライト

### Meyers Singleton

```cpp
ConsoleVariableManager& ConsoleVariableManager::Get() {
    static ConsoleVariableManager instance;  // スレッドセーフ（C++11以降）
    return instance;
}
```

### RAII（Resource Acquisition Is Initialization）

```cpp
class AutoConsoleVariable {
    AutoConsoleVariable(...) {
        // リソース取得（登録）
        ConsoleVariableManager::Get().RegisterVariable(&_variable);
    }
    ~AutoConsoleVariable() {
        // リソース解放
    }
};
```

### テンプレートメタプログラミング

```cpp
template<typename T>
class AutoConsoleVariable {
    // 型ごとに特殊化された実装
};

// 特殊化の例
template<>
void TConsoleVariable<int32_t>::SetFromString(const std::string& value) {
    SetValue(std::stoi(value));
}
```

## 比較: UEとの違い

| 機能 | Zen実装 | UE実装 |
|------|---------|--------|
| 自動登録 | ✅ | ✅ |
| 型安全 | ✅ | ✅ |
| コールバック | ✅ | ✅ |
| エディタ統合 | ❌ | ✅ |
| シリアライゼーション | ❌ | ✅ |
| リフレクション | ❌ | ✅ |
| モジュールシステム | シンプル | 複雑 |

Zenの実装はシンプルで軽量に焦点を当てており、基本機能を提供します。

## まとめ

UnrealEngineのFAutoConsoleVariableが未参照でも削除されない理由は、**コンストラクタの副作用**です。

Zenエンジンでも同じ技術を使用し、以下を実現しました：

1. ✅ 自動登録される型安全なコンソール変数
2. ✅ リンカー最適化に対する耐性
3. ✅ 簡単な使用方法
4. ✅ プラットフォーム非依存（基本機能）
5. ✅ 包括的なテストとドキュメント

この実装により、開発者は以下のように簡単にコンソール変数を定義できます：

```cpp
static AutoConsoleVariable<int32_t> g_CVarDebug("debug.level", "説明", 1);
```

そして、変数はプログラム起動時に自動的に登録され、どこからでもアクセス可能になります。
