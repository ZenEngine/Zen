# AutoConsoleCommandとdynamic_cast削除ガイド

## 概要

コンソール変数システムに以下の機能が追加されました：
1. `AutoConsoleCommand` - コマンドの自動登録
2. dynamic_castを使用しない型安全なアクセス

## AutoConsoleCommand

### 基本的な使い方

```cpp
// コマンドの定義と自動登録
static AutoConsoleCommand GDumpStats(
    u8"debug.dumpstats",
    []() {
        // コマンドが実行されたときの処理
        std::cout << "Dumping statistics..." << std::endl;
    },
    u8"Dump performance statistics"
);
```

### 直接実行

```cpp
// AutoConsoleCommandオブジェクトを直接使用
GDumpStats.Execute();
```

### レジストリ経由での実行

```cpp
auto& registry = ConsoleVariableRegistry::GetInstance();
auto* cmd = registry.FindVariable(u8"debug.dumpstats");

if (cmd != nullptr && cmd->GetType() == ConsoleVariableType::Command)
{
    // 型を確認してからキャスト
    auto* cmdInterface = static_cast<IConsoleCommand*>(cmd);
    cmdInterface->Execute();
}
```

### ラムダ式以外の使用

```cpp
void MyCommandFunction()
{
    // コマンド処理
}

static AutoConsoleCommand GMyCommand(
    u8"my.command",
    MyCommandFunction,
    u8"My custom command"
);
```

## dynamic_cast削除

### 変更前（dynamic_cast使用）

```cpp
// ❌ 古い方法 - dynamic_castを使用
auto& registry = ConsoleVariableRegistry::GetInstance();
auto* intVar = registry.FindVariableTyped<int32_t>(u8"render.maxfps");
if (intVar != nullptr)
{
    int32_t value = intVar->GetValue();
    intVar->SetValue(144);
}
```

### 変更後（std::optional使用）

```cpp
// ✅ 新しい方法 - dynamic_cast不要
auto& registry = ConsoleVariableRegistry::GetInstance();
auto* var = registry.FindVariable(u8"render.maxfps");
if (var != nullptr)
{
    // std::optionalを返すGetメソッド
    auto intValue = var->GetInt();
    if (intValue.has_value())
    {
        int32_t value = intValue.value();
        // 値の使用
    }
    
    // Setメソッド（型が合わない場合は何もしない）
    var->SetInt(144);
}
```

## 型安全なアクセスメソッド

### Getメソッド

すべてのGetメソッドは`std::optional`を返します：

```cpp
std::optional<int32_t> GetInt() const;
std::optional<float> GetFloat() const;
std::optional<bool> GetBool() const;
```

**使用例：**

```cpp
auto* var = registry.FindVariable(u8"some.variable");
if (var != nullptr)
{
    // int型として取得を試みる
    auto intValue = var->GetInt();
    if (intValue.has_value())
    {
        // 成功：変数はint型
        int32_t value = intValue.value();
    }
    else
    {
        // 失敗：変数はint型ではない
    }
}
```

### Setメソッド

Setメソッドは型が合わない場合は何もしません：

```cpp
void SetInt(int32_t value);
void SetFloat(float value);
void SetBool(bool value);
```

**使用例：**

```cpp
auto* var = registry.FindVariable(u8"render.maxfps");
if (var != nullptr)
{
    // 変数がint型ならば設定される
    // int型でなければ何もしない
    var->SetInt(144);
}
```

## 型チェックのベストプラクティス

### 方法1: GetTypeで事前チェック

```cpp
auto* var = registry.FindVariable(u8"some.variable");
if (var != nullptr)
{
    ConsoleVariableType type = var->GetType();
    
    if (type == ConsoleVariableType::Int)
    {
        auto value = var->GetInt();
        // ここでは確実にhas_value() == true
    }
    else if (type == ConsoleVariableType::Float)
    {
        auto value = var->GetFloat();
    }
    else if (type == ConsoleVariableType::Command)
    {
        auto* cmd = static_cast<IConsoleCommand*>(var);
        cmd->Execute();
    }
}
```

### 方法2: std::optionalで直接チェック

```cpp
auto* var = registry.FindVariable(u8"some.variable");
if (var != nullptr)
{
    // 型が合うかどうか試してみる
    if (auto intValue = var->GetInt(); intValue.has_value())
    {
        // int型だった
        int32_t value = intValue.value();
    }
    else if (auto floatValue = var->GetFloat(); floatValue.has_value())
    {
        // float型だった
        float value = floatValue.value();
    }
}
```

## 変更による利点

### 1. RTTI（実行時型情報）不要

dynamic_castを使用しないため、RTTIを無効化してもコンパイル可能：
```
-fno-rtti
```

### 2. 明示的なエラーハンドリング

```cpp
// std::optionalにより、値の取得失敗が明示的
auto value = var->GetInt();
if (!value.has_value())
{
    // エラー処理
}
```

### 3. パフォーマンス向上

- dynamic_castよりもstd::optionalチェックの方が高速
- コンパイル時に型チェックが可能（if constexpr使用）

### 4. 型安全性

```cpp
// 間違った型でアクセスしようとしても安全
auto* var = registry.FindVariable(u8"float.variable");
var->SetInt(42);  // 何もしない（エラーにならない）
```

## マイグレーションガイド

### FindVariableTypedからの移行

**変更前：**
```cpp
auto* intVar = registry.FindVariableTyped<int32_t>(u8"name");
if (intVar != nullptr)
{
    int32_t value = intVar->GetValue();
}
```

**変更後：**
```cpp
auto* var = registry.FindVariable(u8"name");
if (var != nullptr)
{
    auto value = var->GetInt();
    if (value.has_value())
    {
        int32_t intValue = value.value();
    }
}
```

または、より簡潔に：
```cpp
auto* var = registry.FindVariable(u8"name");
if (var != nullptr)
{
    if (auto value = var->GetInt())
    {
        int32_t intValue = *value;
    }
}
```

## まとめ

- ✅ `AutoConsoleCommand`でコマンドを簡単に登録
- ✅ dynamic_cast不要で型安全なアクセス
- ✅ std::optionalによる明示的なエラーハンドリング
- ✅ RTTI無効化可能（-fno-rtti対応）
- ✅ パフォーマンス向上
- ✅ UnrealEngineのFAutoConsoleCommandと同様の使い勝手
