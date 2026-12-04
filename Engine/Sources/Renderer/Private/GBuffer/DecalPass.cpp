#include "DecalPass.h"
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Math/Frustum.h>
#include <ZnRhi/Rhi.h>

#include <algorithm>
#include <cmath>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/Decal.VsDecalBox.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	DecalPass::DecalPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _viewDecals{ device }
	{
		// ---- prepare: G-Buffer 法線+深度のコピー(フルスクリーン MRT2・ブレンド無し・深度なし)。 ----
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.Decal", "VsDecalPrepare");
			desc.pixelShader = shaders.GetBytecode("Passes.Decal", "PsDecalPrepare");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 2;
			desc.colorFormats[0] = kGBufferNormalFormat;   // 法線コピー(oct そのまま)
			desc.colorFormats[1] = rhi::TextureFormat::R32_Float; // 深度コピー
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"DecalPreparePipeline";
			_preparePipeline = psoCache.GetOrCreate(desc);
		}
		// 箱の PSO はデカールのマテリアルごと(MaterialShaderCache の DecalOutside / DecalInside)。
	}

	DecalPass::~DecalPass() = default;

	void DecalPass::AddPass(RenderGraph& graph, const GBufferOutput& gbuffer, RenderView& view, DecalFeature& decals,
		const MaterialBufferRef& materialBuffer, const uint64_t frameIndex)
	{
		// レコード配列は scene の状態(view 非依存)なのでフレーム 1 回。以降のカリング/描画は view ごと。
		decals.UpdateReady(frameIndex);
		const Span<const GpuDecal> packed{ decals.Packed() };
		const Span<const DecalPipelines> packedPipelines{ decals.PackedPipelines() };
		if (packed.empty() || !materialBuffer.IsValid())
		{
			return;
		}

		// ---- per-view: フラスタムカリング + カメラ内外の 2 グループ分割(外 → 内の順で連結)。 ----
		const Frustum frustum{ Frustum::FromViewProjection<DepthConvention::Reversed>(view.GetViewProj()) };
		// カメラワールド位置 = worldToView の逆行列の平行移動列(列ベクトル規約 = 各行の w)。
		const Matrix44f viewToWorld{ view.GetWorldToView().InverseFast() };
		const Vector3f cameraPos{
			viewToWorld.GetRow(0).GetW(), viewToWorld.GetRow(1).GetW(), viewToWorld.GetRow(2).GetW() };

		_scratch.clear();
		_insideScratch.clear();
		_scratchPipelines.clear();
		_insideScratchPipelines.clear();
		for (size_t index{ 0 }; index < packed.size(); ++index)
		{
			const GpuDecal& decal{ packed[index] };
			const Vector3f center{ decal.position[0], decal.position[1], decal.position[2] };
			const float radius{ std::sqrt(
				decal.halfExtents[0] * decal.halfExtents[0]
				+ decal.halfExtents[1] * decal.halfExtents[1]
				+ decal.halfExtents[2] * decal.halfExtents[2]) };
			if (!frustum.Intersects(center, radius))
			{
				continue;
			}
			// 内外判定(near 平面ぶんのマージン込み=front face が near でクリップされる領域は「内」扱い)。
			const Vector3f rel{ cameraPos - center };
			const float margin{ view.GetNearPlane() + 0.05f };
			const float localX{ std::abs(rel.GetX() * decal.basisRight[0] + rel.GetY() * decal.basisRight[1] + rel.GetZ() * decal.basisRight[2]) };
			const float localY{ std::abs(rel.GetX() * decal.basisUp[0] + rel.GetY() * decal.basisUp[1] + rel.GetZ() * decal.basisUp[2]) };
			const float localZ{ std::abs(rel.GetX() * decal.basisForward[0] + rel.GetY() * decal.basisForward[1] + rel.GetZ() * decal.basisForward[2]) };
			const bool inside{ localX <= decal.halfExtents[0] + margin
				&& localY <= decal.halfExtents[1] + margin
				&& localZ <= decal.halfExtents[2] + margin };
			if (inside)
			{
				_insideScratch.push_back(decal);
				_insideScratchPipelines.push_back(packedPipelines[index].inside);
			}
			else
			{
				_scratch.push_back(decal);
				_scratchPipelines.push_back(packedPipelines[index].outside);
			}
		}
		const uint32_t outsideCount{ static_cast<uint32_t>(_scratch.size()) };
		const uint32_t insideCount{ static_cast<uint32_t>(_insideScratch.size()) };
		if (outsideCount + insideCount == 0)
		{
			return;
		}
		_scratch.insert(_scratch.end(), _insideScratch.begin(), _insideScratch.end());
		_scratchPipelines.insert(_scratchPipelines.end(), _insideScratchPipelines.begin(), _insideScratchPipelines.end());
		_viewDecals.Upload(_scratch.data(), static_cast<uint32_t>(_scratch.size()));

		// 描画の区間: 並び(外 → 内、それぞれ sortOrder 順)を保ったまま、同じ PSO が続く所をまとめる。
		// 外と内の境目は PSO が違う(DecalOutside / DecalInside)ので必ず区切れる。
		_runs.clear();
		for (uint32_t index{ 0 }; index < static_cast<uint32_t>(_scratchPipelines.size()); ++index)
		{
			if (!_runs.empty() && _runs.back().pipeline == _scratchPipelines[index])
			{
				++_runs.back().count;
			}
			else
			{
				_runs.push_back(DrawRun{ _scratchPipelines[index], index, 1 });
			}
		}

		// ---- prepare: 法線+深度を transient へコピー(oct 法線の decode-lerp-encode と、
		//      元深度を read-only DSV に回すための分離)。 ----
		rhi::TextureDesc copyDesc{};
		copyDesc.width = view.GetWidth();
		copyDesc.height = view.GetHeight();
		copyDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		copyDesc.format = kGBufferNormalFormat;
		const RGTextureHandle normalCopy{ graph.CreateTexture(u8"DecalNormalCopy", copyDesc) };
		copyDesc.format = rhi::TextureFormat::R32_Float;
		const RGTextureHandle depthCopy{ graph.CreateTexture(u8"DecalDepthCopy", copyDesc) };

		struct PreparePassData
		{
			RGTextureSRV sourceNormal{};
			RGTextureSRV sourceDepth{};
		};
		graph.AddRasterPass<PreparePassData>(
			u8"Passes.DecalPrepare",
			[&](RasterPassBuilder& builder, PreparePassData& passData)
			{
				passData.sourceNormal = builder.Read(graph.CreateSRV(gbuffer.normal));
				passData.sourceDepth = builder.Read(graph.CreateSRV(gbuffer.depth));
				builder.UseColorTarget(graph.CreateRTV(normalCopy), rhi::RenderTargetAction::DontLoad_Store); // 全上書き=クリア不要
				builder.UseColorTarget(graph.CreateRTV(depthCopy), rhi::RenderTargetAction::DontLoad_Store);
			},
			[device = &_device, pipeline = _preparePipeline](
				const RenderGraphRegistry& registry, const PreparePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gDecalConstantsCB constants{};
				constants.sourceNormalIndex = registry.GetSrvIndex(passData.sourceNormal);
				constants.sourceDepthIndex = registry.GetSrvIndex(passData.sourceDepth);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			});

		// 描画の区間はグラフのフレームメモリへ写す(実行のラムダはグラフの実行まで生きる値だけを持つ)。
		const Span<DrawRun> runs{ graph.AllocateFrameArray<DrawRun>(_runs.size()) };
		std::copy(_runs.begin(), _runs.end(), runs.begin());

		// ---- decal box: G-Buffer 3 枚へ Load 合成(外グループ=深度テストあり → 内グループ)。 ----
		struct DecalPassData
		{
			RGTextureSRV depthCopy{};
			RGTextureSRV normalCopy{};
			uint32_t materialBufferSrv{ rhi::InvalidBindlessIndex };
		};
		graph.AddRasterPass<DecalPassData>(
			u8"Passes.Decal",
			[&](RasterPassBuilder& builder, DecalPassData& passData)
			{
				passData.depthCopy = builder.Read(graph.CreateSRV(depthCopy));
				passData.normalCopy = builder.Read(graph.CreateSRV(normalCopy));
				passData.materialBufferSrv = DeclareMaterialBufferRead(builder, materialBuffer);
				builder.UseColorTarget(graph.CreateRTV(gbuffer.baseColor), rhi::RenderTargetAction::Load_Store);
				builder.UseColorTarget(graph.CreateRTV(gbuffer.normal), rhi::RenderTargetAction::Load_Store);
				builder.UseColorTarget(graph.CreateRTV(gbuffer.rm), rhi::RenderTargetAction::Load_Store);
				// 深度はテストのみ(両 PSO とも write off)= read-only DSV(READ_ONLY_DEPTH・状態 DsvRead)。
				builder.UseDepthTarget(graph.CreateDSV(gbuffer.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f,
					/*readOnly*/ true);
			},
			[device = &_device, runs, decalSrv = _viewDecals.Srv(), timeSeconds = view.GetTimeSeconds(),
				viewConstantsVa = view.GetViewConstants(), width = view.GetWidth(), height = view.GetHeight()](
				const RenderGraphRegistry& registry, const DecalPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gDecalConstantsCB constants{};
				constants.decalBufferIndex = decalSrv;
				constants.depthIndex = registry.GetSrvIndex(passData.depthCopy);
				constants.normalCopyIndex = registry.GetSrvIndex(passData.normalCopy);
				constants.invTargetSize[0] = 1.0f / static_cast<float>(width);
				constants.invTargetSize[1] = 1.0f / static_cast<float>(height);
				constants.materialBufferIndex = passData.materialBufferSrv;
				constants.timeSeconds = timeSeconds;
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(viewProj/invViewProj)

				for (const DrawRun& run : runs)
				{
					constants.firstDecal = run.first;
					commandContext.SetPipeline(run.pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Draw(36, run.count, 0, 0);
				}
			});
	}
}
