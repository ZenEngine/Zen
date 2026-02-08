# char8_t移行ガイド

## 概要

コンソール変数システムは、文字列処理に`char`の代わりに`char8_t`を使用するように変更されました。これにより、UTF-8エンコーディングが型レベルで保証され、国際化対応が向上します。

## 変更理由

### 従来の問題点

```cpp
// 従来のコード
static AutoConsoleVariable<int32_t> GVar("name", 42, "help");
//                                        ^^^^^^      ^^^^^^
//                                        char*       char*
//                                        エンコーディング不明確
```

従来の`char*`では：
- エンコーディングが不明確（ASCII? UTF-8? Shift-JIS?）
- 日本語などのマルチバイト文字の扱いが曖昧
- コンパイラによって動作が異なる可能性

### char8_tの利点

```cpp
// 新しいコード
static AutoConsoleVariable<int32_t> GVar(u8"name", 42, u8"help");
//                                        ^^^^^^^^       ^^^^^^^^
//                                        char8_t*       char8_t*
//                                        UTF-8保証
```

`char8_t`を使用することで：
- ✅ UTF-8エンコーディングが型レベルで保証される
- ✅ 日本語などのマルチバイト文字を安全に扱える
- ✅ C++20標準に準拠
- ✅ 型安全性が向上（charとchar8_tが明確に区別される）

## 移行手順

### 1. 文字列リテラルにu8プレフィックスを追加

```cpp
// Before
static AutoConsoleVariable<int32_t> GMaxFPS(
    "render.maxfps",
    60,
    "Maximum FPS"
);

// After
static AutoConsoleVariable<int32_t> GMaxFPS(
    u8"render.maxfps",
    60,
    u8"Maximum FPS"
);
```

### 2. API呼び出しを更新

```cpp
// Before
auto* var = registry.FindVariable("render.maxfps");

// After
auto* var = registry.FindVariable(u8"render.maxfps");
```

### 3. 戻り値の型を更新

```cpp
// Before
const char* name = var->GetName();
const char* help = var->GetHelp();

// After
const char8_t* name = var->GetName();
const char8_t* help = var->GetHelp();
```

### 4. ループでの扱い

```cpp
// Before
for (const auto& [name, var] : registry.GetAllVariables())
{
    // nameはstd::string型
}

// After
for (const auto& [name, var] : registry.GetAllVariables())
{
    // nameはstd::u8string型
}
```

## 型の対応表

| 旧型 | 新型 | 説明 |
|------|------|------|
| `char*` | `char8_t*` | C文字列ポインタ |
| `const char*` | `const char8_t*` | 読み取り専用C文字列ポインタ |
| `std::string` | `std::u8string` | 文字列クラス |
| `"literal"` | `u8"literal"` | 文字列リテラル |

## よくある質問

### Q: char8_tとcharの違いは？

**A:** `char8_t`はC++20で導入された型で、UTF-8文字を表すことが保証されています。`char`はエンコーディングが不明確で、プラットフォームや実装依存です。

### Q: 既存のchar*文字列を使いたい場合は？

**A:** `reinterpret_cast`を使用して変換できますが、UTF-8エンコーディングであることを確認してください：

```cpp
const char* oldStr = "text";
const char8_t* newStr = reinterpret_cast<const char8_t*>(oldStr);
```

### Q: 標準ライブラリ関数（std::cout等）で使えない？

**A:** char8_tは比較的新しい型なので、一部の標準ライブラリ関数は対応していません。必要に応じて`reinterpret_cast`でcharに変換してください：

```cpp
const char8_t* u8str = u8"Hello";
std::cout << reinterpret_cast<const char*>(u8str) << std::endl;
```

### Q: パフォーマンスへの影響は？

**A:** ありません。`char8_t`は`char`と同じサイズ（1バイト）で、実行時のオーバーヘッドはゼロです。型の違いはコンパイル時にのみ存在します。

### Q: C++20が必要？

**A:** はい、`char8_t`はC++20で導入された型です。このプロジェクトはすでにC++20を使用しているため、問題ありません。

## 例：日本語文字列の使用

```cpp
// UTF-8で日本語を含む文字列を定義
static AutoConsoleVariable<int32_t> GMaxFPS(
    u8"描画.最大FPS",
    60,
    u8"1秒あたりの最大フレーム数"
);

// レジストリ経由でアクセス
auto& registry = ConsoleVariableRegistry::GetInstance();
auto* var = registry.FindVariable(u8"描画.最大FPS");
if (var != nullptr)
{
    // 日本語のヘルプテキストを取得
    const char8_t* help = var->GetHelp();
    // u8"1秒あたりの最大フレーム数"が返される
}
```

## まとめ

- ✅ すべての文字列リテラルに`u8`プレフィックスを追加
- ✅ `char*` → `char8_t*`に型を更新
- ✅ UTF-8エンコーディングが保証される
- ✅ 国際化対応が向上
- ✅ C++20標準に準拠

この変更により、コンソール変数システムはより堅牢で国際化に対応したシステムになりました。
