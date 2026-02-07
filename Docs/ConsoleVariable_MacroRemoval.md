# ZEN_CONSOLE_VARIABLE_USEDマクロ削除 - 変更サマリー

## 概要

UnrealEngineと同様に、コンパイラ属性なしでコンソール変数システムが動作するように修正しました。

## 変更理由

ユーザーからの要求：
> UnrealEngineでは、ZEN_CONSOLE_VARIABLE_USEDのようなアトリビュートがなくても動作しているかと思います。
> そのため、ZEN_CONSOLE_VARIABLE_USEDのようなマクロは定義しないで、Linkerで削除されず、動作するようにしてください。

## 技術的な背景

### なぜコンパイラ属性なしで動作するのか？

C++標準により、**副作用のある静的初期化は保証**されます。

```cpp
static AutoConsoleVariable<int32_t> GMaxFPS("render.maxfps", 60, "Max FPS");
```

この静的変数の初期化には以下の特徴があります：

1. **コンストラクタの副作用**
   - `ConsoleVariableRegistry::GetInstance().RegisterVariable()` を呼び出す
   - グローバルレジストリに登録（観測可能な効果）

2. **C++標準の保証**
   - 副作用のある初期化はプログラム起動時に実行される
   - リンカーはこのような初期化を削除できない
   - [basic.start.dynamic] セクションで規定

3. **初期化順序**
   - main関数の前に実行される
   - 同一翻訳単位内では定義順に初期化

### コンパイラ属性が不要な理由

以前の実装では以下の属性を使用していました：

```cpp
// 削除された実装
#if defined(ZEN_COMPILER_MSVC)
    #pragma section(".cvar$a", read)
    #define ZEN_CONSOLE_VARIABLE_USED __declspec(allocate(".cvar$a"))
#elif defined(ZEN_COMPILER_CLANG) || defined(ZEN_COMPILER_GCC)
    #define ZEN_CONSOLE_VARIABLE_USED __attribute__((used))
#else
    #define ZEN_CONSOLE_VARIABLE_USED
#endif
```

これらの属性は**不要**です。理由：

- コンストラクタの副作用により自動的に保護される
- C++標準により保証される
- UnrealEngineも同じアプローチを使用

## 変更内容

### 1. ConsoleVariable.h

**削除:**
- `ZEN_CONSOLE_VARIABLE_USED` マクロの定義全体

**追加:**
```cpp
// リンカー最適化について:
// コンストラクタでレジストリに登録する副作用があるため、
// コンパイラ属性なしでもリンカーによって削除されません。
// これはUnreal Engineと同じアプローチです。
```

### 2. テストコード (ConsoleVariableTest.cpp)

**変更前:**
```cpp
ZEN_CONSOLE_VARIABLE_USED static AutoConsoleVariable<int32_t> GTestIntVariable(...);
```

**変更後:**
```cpp
static AutoConsoleVariable<int32_t> GTestIntVariable(...);
```

### 3. サンプルコード (ConsoleVariableExample.h)

同様にマクロ使用を削除し、説明を更新。

### 4. ドキュメント

以下のドキュメントを更新：
- `Docs/ConsoleVariable.md`
- `Docs/ConsoleVariable_Implementation_Explained.md`

コンパイラ属性が不要であることを明確に説明。

## テスト結果

### Debug ビルド
```
[  PASSED  ] 6 tests.
```

### Release ビルド（最適化あり）
```
[  PASSED  ] 6 tests.
```

すべてのテストが成功し、リンカーの最適化があっても正常に動作します。

## デモンストレーション

以下のコードが正常に動作します（コンパイラ属性なし）：

```cpp
#include <ZnMinimalCore/ConsoleVariable.h>

// コンパイラ属性なし
static AutoConsoleVariable<int32_t> GMaxFPS(
    "render.maxfps", 60, "Maximum FPS"
);

int main() {
    // main関数実行時には既に登録済み
    auto& registry = ConsoleVariableRegistry::GetInstance();
    auto* var = registry.FindVariable("render.maxfps");
    // var != nullptr （変数が見つかる）
}
```

出力（初期化順序）:
```
[Init] Registered: render.maxfps  ← main関数の前
[Main] 変数を検索...               ← main関数内
✓ 変数が見つかりました！
```

## UnrealEngineとの互換性

この実装は、UnrealEngineの`FAutoConsoleVariable`と同じ原理を使用：

1. **静的初期化での自動登録**
   - コンストラクタでグローバルマネージャーに登録
   - main関数の前に実行

2. **コンパイラ属性不要**
   - 副作用による保護
   - C++標準の保証

3. **シングルトンマネージャー**
   - UE: `IConsoleManager`
   - Zen: `ConsoleVariableRegistry`

## まとめ

- ✅ `ZEN_CONSOLE_VARIABLE_USED` マクロを完全に削除
- ✅ コンパイラ属性なしで動作
- ✅ すべてのテストが成功
- ✅ Release ビルド（最適化あり）でも動作
- ✅ UnrealEngineと同じアプローチ
- ✅ C++標準に準拠

この変更により、よりシンプルで保守しやすいコードになり、
UnrealEngineとの互換性も向上しました。
