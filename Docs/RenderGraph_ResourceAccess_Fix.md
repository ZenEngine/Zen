# RenderPassContext リソースアクセス修正

## 問題

`RenderPassContext::GetTexture()` および `GetBuffer()` メソッドが実装されておらず、常に `nullptr` を返していました。

### 症状
- パス実行時に物理リソース（テクスチャ、バッファ）にアクセスできない
- 実際のレンダリングコマンドを記録できない
- 基本的なAPIテストはパスするが、実用的な使用は不可能

### 根本原因
`RenderPassContext` 構造体に `RenderGraph` への参照がなく、リソースのルックアップができなかった。

## 修正内容

### 1. RenderPassContext の拡張

**RenderPass.h**:
```cpp
struct RenderPassContext
{
    nvrhi::ICommandList* commandList = nullptr;
    nvrhi::IDevice* device = nullptr;
    RenderGraph* renderGraph = nullptr;  // ✅ 追加
    
    nvrhi::ITexture* GetTexture(ResourceHandle handle) const;
    nvrhi::IBuffer* GetBuffer(ResourceHandle handle) const;
};
```

### 2. GetTexture/GetBuffer の実装

**RenderPass.cpp**:
```cpp
nvrhi::ITexture* RenderPassContext::GetTexture(ResourceHandle handle) const
{
    if (!renderGraph || !handle.IsValid())
        return nullptr;
    
    RenderGraphResource* resource = renderGraph->GetResource(handle);
    if (!resource)
        return nullptr;
    
    // インポートされたテクスチャを優先
    if (resource->importedTexture)
        return resource->importedTexture;
    
    // 割り当てられたNVRHIテクスチャを返す
    return resource->nvrhiTexture;
}
```

同様に `GetBuffer()` も実装。

### 3. RenderGraph::Execute() の修正

**RenderGraph.cpp**:
```cpp
void RenderGraph::Execute(nvrhi::ICommandList* commandList)
{
    // ...
    _passContext.commandList = commandList;
    _passContext.device = _device;
    _passContext.renderGraph = this;  // ✅ 追加
    // ...
}
```

## 使用例

修正後、パス内でリソースに正しくアクセス可能：

```cpp
renderGraph.AddPass("MyPass", [&](auto& builder) {
    auto colorRT = builder.CreateTexture("Color", desc);
    builder.WriteTexture(colorRT, ResourceAccessFlags::RenderTarget);
    
    // 実行関数内でリソースにアクセス
    auto executeFunc = [colorRT](const RenderPassContext& ctx) {
        // ✅ 実際のテクスチャを取得可能
        nvrhi::ITexture* texture = ctx.GetTexture(colorRT);
        
        if (texture) {
            // レンダリングコマンドを記録
            nvrhi::FramebufferDesc fbDesc;
            fbDesc.addColorAttachment(texture);
            auto framebuffer = ctx.device->createFramebuffer(fbDesc);
            
            ctx.commandList->beginRenderPass(framebuffer);
            // ... ドローコール ...
            ctx.commandList->endRenderPass();
        }
    };
});
```

## テスト

新しいテスト `RenderPassContextResourceAccess` を追加：
- `renderGraph` がnullの場合の動作確認
- 無効なハンドルの処理確認
- GetTexture/GetBuffer の基本動作確認

## 影響

### Before ❌
- リソースアクセスが動作しない
- 実用的な使用不可能

### After ✅
- リソースアクセスが正常に動作
- 実際のレンダリングが可能
- インポート/エクスポートリソースも正しく処理

## Breaking Changes

なし - 内部実装の修正のみで、既存のAPIは変更なし。
