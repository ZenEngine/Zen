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
- ✅ **依存関係解析**: パス間の依存関係を自動解決
- ✅ **リソース状態管理**: 自動的なリソーストランジション
- ✅ **Fluent API**: 直感的なビルダーパターン
- ✅ **マルチAPI対応**: D3D11/D3D12/Vulkan (NVRHI経由)

## クイックスタート

### 基本的な使い方

```cpp
#include <ZnRenderer/RenderGraph/RenderGraph.h>

// 1. RenderGraphを作成
nvrhi::IDevice* device = /* NVRHIデバイス */;
Zen::RenderGraph renderGraph(device);

// 2. パスを追加
renderGraph.AddPass("MyPass", [](Zen::RenderGraphBuilder& builder) {
    // リソースを作成
    Zen::RenderGraphTextureDesc desc;
    desc.width = 1920;
    desc.height = 1080;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.isRenderTarget = true;
    
    auto colorBuffer = builder.CreateTexture("ColorBuffer", desc);
    builder.WriteTexture(colorBuffer, Zen::ResourceAccessFlags::RenderTarget);
});

// 3. コンパイルと実行
renderGraph.Compile();
renderGraph.Execute(commandList);
```

### Deferred Renderingの例

```cpp
Zen::ResourceHandle gbufferColor, gbufferNormal, gbufferDepth;

// GBufferパス
renderGraph.AddPass("GBuffer", [&](auto& builder) {
    gbufferColor = builder.CreateTexture("GBuffer_Color", colorDesc);
    gbufferNormal = builder.CreateTexture("GBuffer_Normal", normalDesc);
    gbufferDepth = builder.CreateTexture("GBuffer_Depth", depthDesc);
    
    builder.WriteTexture(gbufferColor, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(gbufferNormal, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(gbufferDepth, Zen::ResourceAccessFlags::DepthStencil);
});

// ライティングパス
renderGraph.AddPass("Lighting", [&](auto& builder) {
    builder.ReadTexture(gbufferColor, Zen::ResourceAccessFlags::ShaderResource);
    builder.ReadTexture(gbufferNormal, Zen::ResourceAccessFlags::ShaderResource);
    builder.ReadTexture(gbufferDepth, Zen::ResourceAccessFlags::ShaderResource);
    
    auto litColor = builder.CreateTexture("LitColor", colorDesc);
    builder.WriteTexture(litColor, Zen::ResourceAccessFlags::RenderTarget);
});
```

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

- [ ] 非同期コンピュートキュー対応
- [ ] リソースエイリアシング最適化
- [ ] グラフビジュアライゼーション
- [ ] マルチGPU対応

## ライセンス

Zenエンジンのライセンスに準拠します。
