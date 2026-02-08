# Zen RenderGraph

**NvidiaのNRI (NVRHI)を使用したモダンなレンダーグラフシステム**

## 概要

RenderGraphは、レンダリングパスとリソースの依存関係を宣言的に定義し、自動的に最適化するシステムです。

### 参考実装

- Frostbite FrameGraph
- Unity RendeGraph  
- Unreal Engine RDG
- Google Filament RenderGraph

### 主な特徴

- ✅ **自動リソース管理**: トランジェントリソースのライフタイム管理
- ✅ **依存関係解析**: パス間の依存関係を自動解決（トポロジカルソート）
- ✅ **リソース状態管理**: 自動的なリソーストランジション
- ✅ **パスカリング**: 未使用パスの自動削除（エクスポート逆追跡）
- ✅ **Fluent API**: 直感的なビルダーパターン
- ✅ **型安全**: `TextureHandle`/`BufferHandle`による型付きハンドル
- ✅ **GraphViz可視化**: グラフ構造のビジュアライゼーション
- ✅ **マルチAPI対応**: D3D11/D3D12/Vulkan (NVRHI経由)

## クイックスタート

### 基本的な使い方（型安全API）

```cpp
#include <ZnRenderer/RenderGraph/RenderGraph.h>

// 1. RenderGraphを作成
nvrhi::IDevice* device = /* NVRHIデバイス */;
Zen::RenderGraph renderGraph(device);

// 2. パスを追加（型安全なハンドル）
Zen::TextureHandle colorBuffer;
Zen::TextureHandle depthBuffer;

renderGraph.AddPass("MyPass", [&](Zen::RenderGraphBuilder& builder) {
    // テクスチャを作成（型付きハンドル）
    Zen::RenderGraphTextureDesc desc;
    desc.width = 1920;
    desc.height = 1080;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.isRenderTarget = true;
    
    colorBuffer = builder.CreateTexture("ColorBuffer", desc);
    depthBuffer = builder.CreateTexture("DepthBuffer", depthDesc);
    
    // 型安全: テクスチャハンドルはテクスチャAPIにのみ使用可能
    builder.WriteTexture(colorBuffer, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(depthBuffer, Zen::ResourceAccessFlags::DepthStencil);
});

// 3. コンパイルと実行
renderGraph.Compile();
renderGraph.Execute(commandList);

// 4. グラフを可視化（デバッグ用）
renderGraph.SaveVisualization("rendergraph.dot");
```

### Deferred Renderingの例

```cpp
Zen::TextureHandle gbufferColor, gbufferNormal, gbufferDepth;

// GBufferパス
renderGraph.AddPass("GBuffer", [&](auto& builder) {
    gbufferColor = builder.CreateTexture("GBuffer_Color", colorDesc);
    gbufferNormal = builder.CreateTexture("GBuffer_Normal", normalDesc);
    gbufferDepth = builder.CreateTexture("GBuffer_Depth", depthDesc);
    
    builder.WriteTexture(gbufferColor, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(gbufferNormal, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(gbufferDepth, Zen::ResourceAccessFlags::DepthStencil);
});

// ライティングパス（自動的にGBufferパスの後に実行される）
renderGraph.AddPass("Lighting", [&](auto& builder) {
    builder.ReadTexture(gbufferColor, Zen::ResourceAccessFlags::ShaderResource);
    builder.ReadTexture(gbufferNormal, Zen::ResourceAccessFlags::ShaderResource);
    builder.ReadTexture(gbufferDepth, Zen::ResourceAccessFlags::ShaderResource);
    
    auto litColor = builder.CreateTexture("LitColor", colorDesc);
    builder.WriteTexture(litColor, Zen::ResourceAccessFlags::RenderTarget);
});
```

## GraphViz可視化

グラフ構造をビジュアライズ：

```cpp
renderGraph.Compile();
renderGraph.SaveVisualization("graph.dot");

// GraphVizでPNG生成
// dot -Tpng graph.dot -o graph.png
```

色分け：
- 🔵 **青**: レンダーパス
- 🟢 **緑**: トランジェントリソース
- 🟡 **黄**: インポートリソース
- 🔴 **赤**: エクスポートリソース

## ドキュメント

詳細なドキュメントは [Docs/RenderGraph.md](../../Docs/RenderGraph.md) を参照してください。

## サンプル

サンプルコードは `Examples/RenderGraphExample.cpp` を参照：

```bash
# ビルド
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build . -j

# サンプル実行
./bin/examples/RenderGraphExample
```

## アーキテクチャ

```
RenderGraph (メイン)
├── RenderGraphBuilder (ビルダーAPI)
├── RenderPass (パス基底クラス)
│   └── LambdaPass (ラムダベース実装)
└── RenderGraphResource (リソース管理)
    ├── RenderGraphTextureDesc
    └── RenderGraphBufferDesc
```

### 実行フロー

1. **構築**: `AddPass()`でパスとリソースを宣言
2. **コンパイル**: `Compile()`で依存関係解析、最適化
3. **実行**: `Execute()`でNVRHI CommandListに変換して実行
4. **クリア**: `Clear()`で次フレームの準備

## テスト

```bash
cd build
./bin/tests/RendererTests
```

すべてのテストが成功することを確認済みです。

## 今後の拡張

- [ ] NRI直接使用への移行（NVRHI依存の削除）
- [ ] 非同期コンピュートキュー対応
- [ ] リソースエイリアシング最適化の実装
- [ ] バリアバッチング
- [ ] GPU/CPUタイムライン追跡
- [ ] マルチGPU対応

## 最近の更新

### v0.2.0 (2026-02)
- ✅ 型付きリソースハンドル（`TextureHandle`, `BufferHandle`）
- ✅ GraphVizビジュアライゼーション
- ✅ 強化されたパスカリング（エクスポート逆追跡）
- ✅ トポロジカルソートによる実行順序最適化
- ✅ リソースエイリアシング候補の検出

### v0.1.0 (初期リリース)
- ✅ 基本的なRenderGraph実装
- ✅ NVRHI統合

## ライセンス

Zenエンジンのライセンスに準拠します。
