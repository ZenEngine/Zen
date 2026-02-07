# リフレクションシステム (Reflection System)

このドキュメントは、Zenエンジンのリフレクションシステムの実装について説明します。

## 概要

リフレクションシステムは、C++クラスと構造体に関する実行時のメタデータを提供します。これにより、プロパティの動的アクセス、シリアル化、デバッグ情報の表示などが可能になります。

## コアコンポーネント

### RflField (リフレクションフィールド)
プロパティ/フィールドのメタデータを保存します。

```cpp
class RflField
{
public:
    const char* name;          // プロパティ名
    uint32_t offset;           // 構造体内のオフセット (バイト単位)
    uint32_t size;             // プロパティサイズ (バイト単位)
    RflStruct* typeStruct;     // 複雑な型の型情報 (リンクリストとしても使用)
};
```

### RflStruct (リフレクション構造体)
構造体のメタデータを保存します。

```cpp
class RflStruct
{
public:
    RflField* children;        // フィールドのリンクリスト
    uint32_t propertiesSize;   // 構造体の合計サイズ
    uint32_t minAlignment;     // 最小アラインメント要件
};
```

### RflClass (リフレクションクラス)
クラスのメタデータを保存します (RflStructを継承)。

```cpp
class RflClass : public RflStruct
{
public:
    ClassConstructorType classConstructor;  // コンストラクタ関数ポインタ
    ClassFlags classFlags;                   // クラスフラグ
    
    bool HasAnyClassFlags(ClassFlags flagsToCheck) const;
};
```

## マクロシステム

### DETAIL_ZEN_DECLARE_CLASS()
クラス内でStaticClass()メソッドを宣言します。

```cpp
class MyClass
{
    DETAIL_ZEN_DECLARE_CLASS()
    // ...
};
```

### DETAIL_ZEN_IMPLEMENT_CLASS(ClassName, BaseClass)
StaticClass()の実装を生成します。

```cpp
DETAIL_ZEN_IMPLEMENT_CLASS(MyClass, Object)
```

## ユーティリティ関数

### FindProperty
名前でプロパティを検索します。

```cpp
const RflField* FindProperty(const RflClass* rflClass, const char* propertyName);
```

### GetPropertyValuePtr
プロパティ値へのポインタを取得します。

```cpp
void* GetPropertyValuePtr(void* object, const RflField* field);
const void* GetPropertyValuePtr(const void* object, const RflField* field);
```

## 使用例

### 基本的な使用方法

```cpp
// リフレクションクラスの取得
const RflClass* pointClass = GetPointClass();

// クラスメタデータの取得
std::cout << "Size: " << pointClass->GetPropertiesSize() << " bytes\n";

// プロパティの検索
const RflField* xField = FindProperty(pointClass, "x");

// プロパティ値へのアクセス
Point myPoint = {1.0f, 2.0f, 3.0f};
float* xValue = static_cast<float*>(GetPropertyValuePtr(&myPoint, xField));
std::cout << "x value: " << *xValue << "\n";
```

### 完全な例 (Debug.cpp を参照)

`GetPointClass()` 関数は、リフレクションシステムの完全な使用例を示しています:

1. 各フィールドのRflFieldインスタンスを作成
2. フィールドメタデータ (名前、オフセット、サイズ) を設定
3. フィールドをリンクリストで接続
4. RflClassを初期化してすべてのメタデータを保存

## 現在の制限事項

1. **手動登録**: 現在、リフレクションメタデータは手動で設定する必要があります。将来的には、コード生成ツールがこのプロセスを自動化します。

2. **基本的な型のサポート**: 現在の実装は基本的な型をサポートしています。複雑な型 (ネストされた構造体、配列など) のサポートは進行中です。

3. **プロパティアクセス**: 現在、ポインタベースのアクセスのみサポートしています。型安全なアクセサーは将来追加される予定です。

## 将来の拡張

- コード生成ツールによる自動リフレクションメタデータ生成
- 複雑な型 (配列、ポインタ、ネストされた構造体) のサポート
- プロパティの属性とアノテーション
- シリアル化/デシリアル化のサポート
- ブループリントとスクリプト統合のサポート

## ビルド

リフレクションシステムはMinimalCoreライブラリの一部です:

```bash
mkdir build
cd build
cmake ..
cmake --build .
```

## テスト

`ReflectionExample.cpp` ファイルは、リフレクションシステムの使用方法を示しています。
