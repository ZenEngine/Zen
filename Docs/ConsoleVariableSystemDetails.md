# コンソール変数システム - 実装の詳細と理論

## 問題: なぜUEのFAutoConsoleVariableは未参照なのにリンカーに削除されないのか？

### 通常のケース（削除される例）

```cpp
// 通常のstatic変数は未参照なら削除される
static int32_t g_UnusedVariable = 42;

int main() {
    // g_UnusedVariableを使用しない
    return 0;
}
```

このコードをリンクすると、`g_UnusedVariable`は「デッドコード除去」により削除されます。
これは最適化の一環として、使用されていないシンボルを削除することで実行ファイルサイズを削減する仕組みです。

### UE方式（削除されない例）

```cpp
// UE風の自動登録変数
static AutoConsoleVariable<int32_t> g_CVarDebug(
    "debug.level",
    "デバッグレベル",
    1
);

int main() {
    // g_CVarDebugを直接参照しない！
    // でも削除されない
    return 0;
}
```

**なぜ削除されないのか？**

## 理由1: コンストラクタの副作用

### C++の静的初期化の仕組み

C++では、グローバルやstaticストレージ期間を持つオブジェクトは、`main()`関数の実行**前**に初期化されます。

```cpp
// プログラムの実行順序
// 1. グローバル/static変数のコンストラクタ実行 ← ここ！
// 2. main()関数実行
// 3. main()関数終了
// 4. グローバル/static変数のデストラクタ実行
```

### AutoConsoleVariableのコンストラクタ

```cpp
template<typename T>
class AutoConsoleVariable
{
public:
    AutoConsoleVariable(const char* name, const char* help, const T& defaultValue)
        : _variable(name, help, defaultValue)
    {
        // ★ここが重要★
        // コンストラクタ内でマネージャーに登録
        ConsoleVariableManager::Get().RegisterVariable(&_variable);
    }
    // ...
};
```

このコンストラクタは**副作用**を持ちます：
- マネージャーのシングルトンインスタンスを取得
- 変数をマネージャーに登録

### リンカーの視点

リンカーは以下のように考えます：

1. `g_CVarDebug`という変数がある
2. この変数のコンストラクタが実行される
3. コンストラクタ内で外部関数（`RegisterVariable`）を呼び出している
4. **この呼び出しは副作用であり、プログラムの動作に影響する可能性がある**
5. したがって、この変数は削除できない

### なぜ通常の変数は削除されるのか？

```cpp
static int32_t g_UnusedVariable = 42;
```

この場合：
1. 初期化は単なる値の代入（副作用なし）
2. どこからも参照されていない
3. 削除してもプログラムの動作に影響しない
4. したがって、安全に削除できる

## 理由2: ODR（One Definition Rule）の保証

C++の規格では、以下が保証されています：

> 静的ストレージ期間を持つオブジェクトの初期化は、main()関数の実行前に完了しなければならない。

これは**言語レベルの保証**であり、最適化によって変更することはできません。

## 理由3: プラットフォーム固有の属性

さらに確実にするため、コンパイラ固有の属性を使用できます。

### GCC/Clang: `__attribute__((used))`

```cpp
__attribute__((used)) static AutoConsoleVariable<int32_t> g_CVarDebug(...);
```

`used`属性は、コンパイラに対して以下を宣言します：
- このシンボルは使用されている
- デッドコード除去の対象外にする
- リンカーはこのシンボルを保持しなければならない

### MSVC: `#pragma comment(linker, "/include:...")`

```cpp
#pragma comment(linker, "/include:g_CVarDebug")
static AutoConsoleVariable<int32_t> g_CVarDebug(...);
```

これはリンカーに直接指示を出します：
- 指定されたシンボルを必ず含める
- 最適化の対象外にする

## 実装の詳細

### 1. Meyers Singleton パターン

```cpp
ConsoleVariableManager& ConsoleVariableManager::Get()
{
    static ConsoleVariableManager instance;
    return instance;
}
```

**特徴:**
- 初回アクセス時に初期化（Lazy Initialization）
- C++11以降はスレッドセーフ
- 明示的なロックは不要

**なぜスレッドセーフなのか？**

C++11の規格により、静的ローカル変数の初期化は以下のように保証されます：

```
複数のスレッドが同時にアクセスした場合：
1. 最初のスレッドが初期化を開始
2. 他のスレッドは初期化が完了するまで待機
3. 初期化完了後、すべてのスレッドが同じインスタンスにアクセス
```

### 2. 初期化順序の問題

**問題:**
グローバル変数の初期化順序は、異なる翻訳単位（.cppファイル）間では未定義です。

**解決策:**
Meyers Singletonを使用することで、初回アクセス時に確実に初期化されます。

```cpp
// ファイル1.cpp
static AutoConsoleVariable<int32_t> Var1("var1", "説明", 1);
// ↓ コンストラクタ内で
ConsoleVariableManager::Get().RegisterVariable(&_variable);
// ↑ この時点で初めてシングルトンが初期化される

// ファイル2.cpp
static AutoConsoleVariable<int32_t> Var2("var2", "説明", 2);
// ↓ コンストラクタ内で
ConsoleVariableManager::Get().RegisterVariable(&_variable);
// ↑ すでに初期化済みなので、同じインスタンスを使用
```

### 3. RAII（Resource Acquisition Is Initialization）

AutoConsoleVariableはRAIIパターンを使用しています：

```cpp
class AutoConsoleVariable
{
public:
    // コンストラクタ: リソース取得（登録）
    AutoConsoleVariable(...) 
    {
        ConsoleVariableManager::Get().RegisterVariable(&_variable);
    }

    // デストラクタ: リソース解放（必要に応じて）
    ~AutoConsoleVariable() 
    {
        // 必要であれば登録解除
    }
};
```

## マクロの実装

### GCC/Clang版

```cpp
#define ZEN_DEFINE_CONSOLE_VARIABLE(Type, VarName, Name, Help, DefaultValue) \
    __attribute__((used)) static zen::AutoConsoleVariable<Type> VarName(Name, Help, DefaultValue)
```

**属性の位置に注意:**
- `__attribute__((used))`は宣言の**前**に配置
- これにより、変数宣言全体に属性が適用される

### MSVC版

```cpp
#define ZEN_DEFINE_CONSOLE_VARIABLE(Type, VarName, Name, Help, DefaultValue) \
    __pragma(comment(linker, "/include:" #VarName)) \
    static zen::AutoConsoleVariable<Type> VarName(Name, Help, DefaultValue)
```

**`/include`オプション:**
- リンカーに対して、指定されたシンボルを必ず含めるよう指示
- デッドコード除去の対象外にする

## リンカー最適化の段階

現代のビルドシステムでは、複数の段階で最適化が行われます：

### 1. コンパイラレベル（オブジェクトファイル生成）

```bash
g++ -O2 -c file.cpp -o file.o
```

- 使用されていないローカル変数を削除
- インライン展開
- デッドコード除去

### 2. リンカーレベル（実行ファイル生成）

```bash
g++ file1.o file2.o -o program
```

- 未使用のグローバルシンボルを削除
- セクション単位の最適化（`-ffunction-sections`, `-fdata-sections`）
- デッドコード除去（`-Wl,--gc-sections`）

### 3. LTO（Link Time Optimization）

```bash
g++ -flto file1.cpp file2.cpp -o program
```

- コンパイル単位を超えた最適化
- より積極的なインライン化
- より積極的なデッドコード除去

**AutoConsoleVariableの対策:**

1. コンストラクタの副作用 → すべての段階で保護
2. `__attribute__((used))` → コンパイラレベルで保護
3. `/include` → リンカーレベルで保護

## 実証実験

### テストプログラム

```cpp
// これらの変数はmain()で一切参照されない
static AutoConsoleVariable<int32_t> UnreferencedVar1(...);
static AutoConsoleVariable<int32_t> UnreferencedVar2(...);
static AutoConsoleVariable<int32_t> UnreferencedVar3(...);

int main() {
    // 変数を直接参照しない
    // マネージャー経由でのみアクセス
    auto* var = ConsoleVariableManager::Get().FindVariable("unreferenced.var1");
    // var != nullptr である！
}
```

### 結果

最適化レベル`-O2`でコンパイルしても、すべての未参照変数が正しく登録されています。

```
✅ unreferenced.var1 は登録されています！
✅ unreferenced.var2 は登録されています！
✅ unreferenced.var3 は登録されています！
```

## 比較: 他の手法

### 方法1: 明示的な参照配列

```cpp
void* g_ForceLink[] = {
    &g_CVarDebug,
    &g_CVarTimeScale,
    // ...
};
```

**問題点:**
- 新しい変数を追加するたびに配列を更新する必要がある
- 保守性が低い

### 方法2: カスタムセクション

```cpp
__attribute__((section("console_vars")))
static AutoConsoleVariable<int32_t> g_CVarDebug(...);
```

**問題点:**
- プラットフォーム依存性が高い
- リンカースクリプトの調整が必要

### 方法3: コンストラクタの副作用（採用した方法）

```cpp
static AutoConsoleVariable<int32_t> g_CVarDebug(...);
```

**利点:**
- プラットフォーム非依存（基本機能）
- 自動的に機能
- 保守性が高い
- プラットフォーム固有の最適化も追加可能

## まとめ

UEのFAutoConsoleVariableが未参照でも削除されない理由：

1. **C++言語仕様による保証**: グローバル/static変数のコンストラクタは必ず実行される
2. **コンストラクタの副作用**: 外部関数を呼び出すため、リンカーは削除できない
3. **プラットフォーム固有の保護**: `__attribute__((used))`や`/include`で追加保護
4. **Meyers Singleton**: 初期化順序の問題を回避

この仕組みにより、開発者は以下のように簡単にコンソール変数を定義できます：

```cpp
static AutoConsoleVariable<int32_t> g_CVarDebug("debug.level", "説明", 1);
```

そして、変数はプログラム起動時に自動的に登録され、どこからでもアクセス可能になります。
