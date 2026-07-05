#include <ZnRenderIntegration/ViewportRenderer.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
// PerView.slang の PerView(b1)の生成ミラー(gViewParamsCB)。PerView を import する任意のエントリの .g.h に含まれる。
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// 手書きミラーは廃止。レイアウトは .g.h の static_assert が保証する。
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	// 結線層の責務は **view の準備だけ**: ViewportContext(camera/size・Engine)から RenderView を組み、
	// per-view 定数を upload する。パス構成(G-Buffer → ライティング)の実行は Renderer の RenderPipeline。
	RGTextureHandle RenderViewport(RenderGraph& graph, RenderSystem& system, const ViewportContext& context)
	{
		rhi::Device& device{ system.GetDevice() };
		const uint32_t width{ context.GetViewport().Width() };
		const uint32_t height{ context.GetViewport().Height() };

		// ローカル RenderView を組む(サイズ確定後=初回/リサイズで不正にならない)。
		RenderView view{};
		if (const CameraState* camera{ context.Camera() })
		{
			view = BuildRenderView(*camera, width, height);
		}
		else
		{
			view.SetDimensions(width, height);
		}

		// per-view 定数(viewProj + invViewProj + cameraWorldPos)を upload し view へ GpuVirtualAddress を載せる。
		PerViewConstants perView{};
		perView.viewProj = view.ViewProj();
		perView.invViewProj = view.ViewProj().InverseFast();
		if (const CameraState* camera{ context.Camera() })
		{
			std::memcpy(&perView.cameraWorldPos, &camera->position, sizeof(perView.cameraWorldPos));
		}
		const rhi::TransientAllocation viewConstants{ device.AllocateTransient(sizeof(PerViewConstants), 256) };
		std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
		view.SetViewConstants(viewConstants.gpuAddress);

		// 準備済み view + scene をパイプラインへ(collect/G-Buffer/ライティングは Renderer 側)。
		return system.GetRenderPipeline().Render(graph, context.Scene(), view);
	}
}
