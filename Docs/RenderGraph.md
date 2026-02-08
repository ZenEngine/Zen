# Zen RenderGraph API

NvidiaのNRIを使用したRenderGraphシステムのドキュメントです。

## 概要

RenderGraphは、レンダリングパスとリソースの依存関係を自動的に管理する高レベルレンダリングAPIです。
以下の参考実装をベースに設計されています：
- **Frostbite FrameGraph**
- **Unity RendeGraph**
- **Unreal Engine RDG**
- **Google Filament RenderGraph**

### 主な機能

1. **自動リソース管理**: トランジェントリソースのライフタイム管理
2. **依存関係解析**: パス間の依存関係を自動解決とトポロジカルソート
3. **リソーストランジション**: リソース状態の自動遷移
4. **パスカリング**: 未使用のパスを自動削除（エクスポートリソースからの逆追跡）
5. **メモリ最適化**: リソースエイリアシング候補の検出
6. **型安全なAPI**: `TextureHandle`と`BufferHandle`による型付きハンドル
7. **GraphViz可視化**: グラフ構造のビジュアライゼーション

## 新機能: 型付きResourceHandle

RenderGraphは型安全なリソースハンドルをサポートしています：

```cpp
// 型付きハンドル（推奨）
Zen::TextureHandle colorRT = builder.CreateTexture("ColorRT", desc);
Zen::BufferHandle vertexBuffer = builder.CreateBuffer("VertexBuffer", bufDesc);

// 型安全: コンパイル時にエラー
builder.WriteTexture(colorRT, ...);     // ✅ OK
builder.WriteTexture(vertexBuffer, ...); // ❌ コンパイルエラー

// 下位互換性のため、従来のResourceHandleも使用可能
Zen::ResourceHandle legacy = colorRT;  // 自動変換
```

## 基本的な使い方

### 1. RenderGraphの作成

```cpp
#include <ZnRenderer/RenderGraph/RenderGraph.h>
#include <nvrhi/nvrhi.h>

// NVRHIデバイスを取得（アプリケーションで作成）
nvrhi::IDevice* device = GetMyDevice();

// RenderGraphを作成
Zen::RenderGraph renderGraph(device);
```

### 2. リソースの定義

#### トランジェントテクスチャの作成

```cpp
renderGraph.AddPass("MyRenderPass", [&](Zen::RenderGraphBuilder& builder) {
    // レンダーターゲット用のテクスチャを作成
    Zen::RenderGraphTextureDesc colorDesc;
    colorDesc.width = 1920;
    colorDesc.height = 1080;
    colorDesc.format = nvrhi::Format::RGBA8_UNORM;
    colorDesc.isRenderTarget = true;
    colorDesc.debugName = "ColorBuffer";
    
    auto colorBuffer = builder.CreateTexture("ColorBuffer", colorDesc);
    
    // デプスバッファの作成
    Zen::RenderGraphTextureDesc depthDesc;
    depthDesc.width = 1920;
    depthDesc.height = 1080;
    depthDesc.format = nvrhi::Format::D24S8;
    depthDesc.isRenderTarget = true;
    depthDesc.debugName = "DepthBuffer";
    
    auto depthBuffer = builder.CreateTexture("DepthBuffer", depthDesc);
    
    // リソースへの書き込みアクセスを宣言
    builder.WriteTexture(colorBuffer, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(depthBuffer, Zen::ResourceAccessFlags::DepthStencil);
});
```

#### 外部リソースのインポート

```cpp
// 既存のNVRHIテクスチャをインポート
nvrhi::ITexture* myTexture = /* ... */;
auto importedHandle = renderGraph.ImportTexture("ImportedTexture", myTexture);
```

### 3. レンダーパスの追加

#### ラムダベースのパス

```cpp
renderGraph.AddPass("GeometryPass", [&](Zen::RenderGraphBuilder& builder) {
    // リソースの作成と宣言
    auto colorRT = builder.CreateTexture("GBuffer_Color", colorDesc);
    auto normalRT = builder.CreateTexture("GBuffer_Normal", normalDesc);
    auto depthRT = builder.CreateTexture("GBuffer_Depth", depthDesc);
    
    builder.WriteTexture(colorRT, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(normalRT, Zen::ResourceAccessFlags::RenderTarget);
    builder.WriteTexture(depthRT, Zen::ResourceAccessFlags::DepthStencil);
    
    // パスの実行内容を設定
    auto executeFunc = [colorRT, normalRT, depthRT](const Zen::RenderPassContext& ctx) {
        nvrhi::ICommandList* cmdList = ctx.commandList;
        
        // レンダリングコマンドを記録
        nvrhi::ITexture* color = ctx.GetTexture(colorRT);
        nvrhi::ITexture* normal = ctx.GetTexture(normalRT);
        nvrhi::ITexture* depth = ctx.GetTexture(depthRT);
        
        // フレームバッファの設定
        nvrhi::FramebufferDesc fbDesc;
        fbDesc.addColorAttachment(color);
        fbDesc.addColorAttachment(normal);
        fbDesc.setDepthAttachment(depth);
        
        nvrhi::FramebufferHandle framebuffer = ctx.device->createFramebuffer(fbDesc);
        
        // レンダリング
        cmdList->beginRenderPass(framebuffer);
        // ... ドローコール ...
        cmdList->endRenderPass();
    };
    
    // 実行関数を持つLambdaPassを追加
    builder.GetCurrentPass()->Execute = executeFunc;
});
```

#### ライティングパス（前のパスのリソースを読む）

```cpp
renderGraph.AddPass("LightingPass", [&](Zen::RenderGraphBuilder& builder) {
    // 前のパスで作成されたリソースを読み取り
    auto gbufferColor = /* handle from previous pass */;
    auto gbufferNormal = /* handle from previous pass */;
    auto gbufferDepth = /* handle from previous pass */;
    
    builder.ReadTexture(gbufferColor, Zen::ResourceAccessFlags::ShaderResource);
    builder.ReadTexture(gbufferNormal, Zen::ResourceAccessFlags::ShaderResource);
    builder.ReadTexture(gbufferDepth, Zen::ResourceAccessFlags::ShaderResource);
    
    // 出力バッファ
    auto litColor = builder.CreateTexture("LitColor", colorDesc);
    builder.WriteTexture(litColor, Zen::ResourceAccessFlags::RenderTarget);
    
    // 実行
    // ...
});
```

### 4. グラフのコンパイルと実行

```cpp
// グラフをコンパイル（依存関係解析、リソース割り当て）
if (renderGraph.Compile())
{
    // NVRHIコマンドリストを取得
    nvrhi::CommandListHandle commandList = device->createCommandList();
    commandList->open();
    
    // グラフを実行
    renderGraph.Execute(commandList);
    
    commandList->close();
    device->executeCommandList(commandList);
}

// 次のフレームのためにクリア
renderGraph.Clear();
```

## 高度な使用例

### リソースのエクスポート

```cpp
nvrhi::ITexture* finalColor = nullptr;

renderGraph.AddPass("FinalPass", [&](Zen::RenderGraphBuilder& builder) {
    auto output = builder.CreateTexture("FinalOutput", desc);
    builder.WriteTexture(output, Zen::ResourceAccessFlags::RenderTarget);
    
    // リソースをエクスポート（グラフ外で使用するため）
    renderGraph.ExportTexture(output, &finalColor);
});

renderGraph.Compile();
renderGraph.Execute(commandList);

// finalColorをプレゼント用に使用
```

### カスタムパスクラス

```cpp
class MyCustomPass : public Zen::RenderPass
{
public:
    MyCustomPass(const std::string& name, /* カスタムパラメータ */)
        : RenderPass(name)
    {
    }
    
    void Execute(const Zen::RenderPassContext& context) override
    {
        // カスタムレンダリングロジック
    }
};

// カスタムパスの追加
renderGraph.AddPass<MyCustomPass>("CustomPass", 
    [](Zen::RenderGraphBuilder& builder) {
        // リソースの宣言
    },
    /* カスタムパラメータ */
);
```

### コンピュートパス

```cpp
renderGraph.AddPass("ComputePass", [&](Zen::RenderGraphBuilder& builder) {
    auto inputBuffer = builder.ImportBuffer("Input", myInputBuffer);
    auto outputBuffer = builder.CreateBuffer("Output", bufferDesc);
    
    builder.ReadBuffer(inputBuffer, Zen::ResourceAccessFlags::ShaderResource);
    builder.WriteBuffer(outputBuffer, Zen::ResourceAccessFlags::UnorderedAccess);
    
    // コンピュートシェーダーの実行
    // ...
});
```

## アーキテクチャ

### コンポーネント

1. **RenderGraph**: メインクラス。グラフの構築、コンパイル、実行を管理
2. **RenderGraphBuilder**: パス内でリソースを宣言するためのビルダーAPI
3. **RenderPass**: 個々のレンダリングパスの基底クラス
4. **RenderGraphResource**: リソースの内部表現
5. **ResourceHandle**: リソースへの不透明な参照

### 実行フロー

```
1. AddPass() → パスとリソースの登録
2. Compile() → 依存関係解析、カリング、リソース割り当て
3. Execute() → パスの順序実行、リソーストランジション
4. Clear() → 次のフレームの準備
```

### リソース状態管理

RenderGraphは、リソースアクセスフラグに基づいて自動的にNVRHIリソース状態を決定します：

- `ResourceAccessFlags::RenderTarget` → `ResourceStates::RenderTarget`
- `ResourceAccessFlags::DepthStencil` → `ResourceStates::DepthWrite`
- `ResourceAccessFlags::UnorderedAccess` → `ResourceStates::UnorderedAccess`
- `ResourceAccessFlags::ShaderResource` → `ResourceStates::ShaderResource`

## GraphVizによる可視化

RenderGraphは、グラフ構造をGraphViz形式（DOT）でエクスポートできます：

### DOTファイルの生成

```cpp
renderGraph.Compile();

// DOTファイルとして保存
renderGraph.SaveVisualization("rendergraph.dot");

// または、DOT文字列を直接取得
std::string dotContent = renderGraph.ExportToDot();
```

### PNG画像の生成

GraphVizがインストールされている環境では、DOTファイルから画像を生成できます：

```bash
# コマンドラインから
dot -Tpng rendergraph.dot -o rendergraph.png

# またはプログラムから
#include <ZnRenderer/RenderGraph/RenderGraphVisualizer.h>

Zen::RenderGraphVisualizer::GeneratePNG("rendergraph.dot", "rendergraph.png");
```

### 可視化の色分け

- **青色ノード**: レンダーパス
- **緑色ノード**: トランジェントリソース（グラフ内で生成・破棄）
- **黄色ノード**: インポートリソース（外部から提供）
- **赤色ノード**: エクスポートリソース（外部で使用）
- **赤色エッジ**: 書き込み依存（Pass → Resource）
- **青色エッジ**: 読み取り依存（Resource → Pass）

### 例

```
+------------------+
| GeometryPass     |  (青)
+------------------+
         |
         | Write (赤)
         v
  +--------------+
  | GBuffer_Color|  (緑 - Transient)
  +--------------+
         |
         | Read (青)
         v
+------------------+
| LightingPass     |  (青)
+------------------+
         |
         | Write (赤)
         v
  +--------------+
  | FinalColor   |  (赤 - Exported)
  +--------------+
```

## グラフコンパイルの詳細

### 1. 依存関係解析

各パスが読み書きするリソースを追跡し、完全な依存関係グラフを構築します。

### 2. パスカリング

エクスポートリソースから逆方向に追跡し、最終出力に寄与しないパスを削除：

```cpp
// デバッグビジュアライゼーションパスは、
// そのリソースがエクスポートされない限り自動的にカリングされる
renderGraph.AddPass("DebugVisualization", [&](auto& builder) {
    auto debugTex = builder.CreateTexture("Debug", desc);
    builder.WriteTexture(debugTex, ...);
    // debugTexがエクスポートされていない場合、このパスは削除される
});
```

### 3. トポロジカルソート

依存関係に基づいて最適な実行順序を決定（Kahn's algorithm使用）：

```cpp
// パスは登録順ではなく、依存関係に基づいて並び替えられる
renderGraph.AddPass("LightingPass", ...);    // 後に登録
renderGraph.AddPass("GeometryPass", ...);    // 先に登録

// 実行順序は自動的に: GeometryPass → LightingPass
```

### 4. リソースライフタイム分析

各リソースの使用期間を計算し、メモリエイリアシング候補を検出：

```cpp
// ライフタイムが重ならないリソースは同じメモリを共有可能
// Resource A: Pass 0-2
// Resource B: Pass 5-7  → A と B はエイリアシング可能
```

## 将来の拡張

- [ ] 非同期コンピュート対応
- [ ] リソースエイリアシング最適化
- [ ] 詳細なデバッグビジュアライゼーション
- [ ] グラフのシリアライゼーション
- [ ] マルチGPU対応

## 参考資料

- [NVRHI Documentation](https://github.com/NVIDIAGameWorks/nvrhi)
- [FrameGraph - GDC 2017](https://www.gdcvault.com/play/1024612/FrameGraph-Extensible-Rendering-Architecture-in)
- [Render Graphs and Vulkan](https://themaister.net/blog/2017/08/15/render-graphs-and-vulkan-a-deep-dive/)
