#include <ZnEntry/EngineLoop.h>
#include <ZnRhi/Rhi.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnRenderer/RenderGraph/RenderGraph.h>
#include <ZnRenderer/RenderGraph/FrameGraphTexture2D.h>
#include <ZnRenderer/RenderGraph/RenderPassContext.h>
#include <memory>

namespace zen
{
EngineLoop::~EngineLoop() = default;

void EngineLoop::PreInit(PlatformBaseWindow* window)
{
// RHI インスタンスを作成し、デバイスを初期化する。
_instance.reset(CreateInstance({}));
if (!_instance)
{
return;
}

_device.reset(_instance->CreateDevice());
if (!_device)
{
return;
}

// コマンドリストを作成する。
_commandList.reset(_device->CreateCommandList());
_graphicsQueue = _device->GetGraphicsQueue();

// スワップチェーンを作成する。
if (window != nullptr)
{
_viewportWidth = static_cast<uint32_t>(window->GetWidth());
_viewportHeight = static_cast<uint32_t>(window->GetHeight());

const SwapChainDesc swapChainDesc
{
.width = _viewportWidth,
.height = _viewportHeight,
.numBackBuffers = 3,
.format = TextureFormat::BGRA8Unorm,
.windowHandle = window->GetNativeWindowHandle(),
};
_swapChain.reset(_device->CreateSwapChain(swapChainDesc));
}
}

void EngineLoop::Tick()
{
if (!_commandList || !_swapChain || !_graphicsQueue)
{
return;
}

// バックバッファを取得する。
ITexture* backBuffer = _swapChain->GetCurrentBackBuffer();
if (!backBuffer)
{
return;
}

// コマンドリストの記録を開始する。
_commandList->Open();

// FrameGraph を使ってレンダーグラフを構築・実行する。
RenderGraph renderGraph;

// バックバッファを FrameGraph に登録する。
const FrameGraphTexture2D::Desc backBufferDesc
{
.width = _viewportWidth,
.height = _viewportHeight,
.format = TextureFormat::BGRA8Unorm,
.usage = TextureUsage::RenderTarget,
};
const FrameGraphResource backBufferHandle = renderGraph.ImportTexture2D("BackBuffer", backBufferDesc, backBuffer);

// 画面クリアパスを追加する。
struct ClearPassData
{
FrameGraphResource backBuffer;
};

renderGraph.AddPass<ClearPassData>(
"ClearPass",
[&](FrameGraph::Builder& builder, ClearPassData& data)
{
data.backBuffer = builder.write(backBufferHandle);
// 外部リソースへの書き込みをサイドエフェクトとしてマークし、カリングされないようにする。
builder.setSideEffect();
},
[](const ClearPassData& data, FrameGraphPassResources& resources, void* ctx)
{
auto* passCtx = static_cast<RenderPassContext*>(ctx);
auto& tex = resources.get<FrameGraphTexture2D>(data.backBuffer);

// バックバッファをレンダーターゲットに遷移させてクリアし、Present 状態に戻す。
passCtx->commandList->TransitionBarrier(tex.texture, ResourceState::Present, ResourceState::RenderTarget);
passCtx->commandList->ClearRenderTarget(tex.texture, 0.0f, 0.0f, 0.5f, 1.0f);
passCtx->commandList->TransitionBarrier(tex.texture, ResourceState::RenderTarget, ResourceState::Present);
});

renderGraph.Compile();

RenderPassContext passCtx{ .commandList = _commandList.get() };
renderGraph.Execute(&passCtx);

// コマンドリストを閉じて実行する。
_commandList->Close();
_graphicsQueue->Execute(_commandList.get());

// フレームを表示する。
_swapChain->Present(1);

// GPU の処理完了を待つ。
_graphicsQueue->WaitForIdle();
}
}
