#include "ProbeBakePass.h"
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Matrix44.h>
#include <algorithm>
#include <cmath>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/ProbeBake.CsProbeBake.g.h>
#include <Passes/GiProbeDebug.PsGiProbeDebug.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogProbeBake, Info, All);
	}

	ProbeBakePass::ProbeBakePass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.ProbeBake", "CsProbeBake");
		desc.debugName = u8"ProbeBakePipeline";
		_pipeline = device.CreateComputePipeline(desc);

		desc.computeShader = shaders.GetBytecode("Passes.ProbeBake", "CsProbeVolumeBake");
		desc.debugName = u8"ProbeVolumeBakePipeline";
		_volumePipeline = device.CreateComputePipeline(desc);

		// デバッグ球(r.GI.ShowProbes)。HDR シーンカラーへ不透明で描く。シーン深度を深度ターゲットに
		// 固定機能の GREATER テスト+書き込み(reverse-Z)=シーンとの遮蔽と球同士の前後の両方が正しくなる。
		{
			rhi::GraphicsPipelineDesc debugDesc{};
			debugDesc.vertexShader = shaders.GetBytecode("Passes.GiProbeDebug", "VsGiProbeDebug");
			debugDesc.pixelShader = shaders.GetBytecode("Passes.GiProbeDebug", "PsGiProbeDebug");
			debugDesc.topology = rhi::PrimitiveTopology::TriangleList;
			debugDesc.raster.cullMode = rhi::CullMode::None;
			debugDesc.depthStencil.depthTestEnable = true;
			debugDesc.depthStencil.depthWriteEnable = true;
			debugDesc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
			debugDesc.numColorTargets = 1;
			debugDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
			debugDesc.depthFormat = rhi::TextureFormat::D32_Float;
			debugDesc.debugName = u8"GiProbeDebugPipeline";
			_debugSpheresPipeline = device.CreateGraphicsPipeline(debugDesc);
		}

		rhi::BufferDesc shDesc{};
		shDesc.sizeInBytes = 9ull * 16ull; // float4×9(EvaluateIrradianceSh のレイアウト)
		shDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		shDesc.memory = rhi::MemoryAccess::GpuOnly;
		shDesc.debugName = u8"ProbeBakeIrradianceSh";
		_shBuffer = device.CreateBuffer(shDesc);
	}

	ProbeBakePass::~ProbeBakePass()
	{
		for (rhi::BufferHandle& atlas : _volumeAtlases)
		{
			if (atlas.IsValid()) { _device.DestroyBuffer(atlas); }
		}
		if (_shBuffer.IsValid()) { _device.DestroyBuffer(_shBuffer); }
		if (_debugSpheresPipeline.IsValid()) { _device.DestroyPipeline(_debugSpheresPipeline); }
		if (_volumePipeline.IsValid()) { _device.DestroyPipeline(_volumePipeline); }
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	uint32_t ProbeBakePass::IrradianceShSrv() const
	{
		return _device.GetSrvIndex(_shBuffer);
	}

	uint32_t ProbeBakePass::VolumeAtlasSrv() const
	{
		return _device.GetSrvIndex(_volumeAtlases[_volumeFront]);
	}

	void ProbeBakePass::AddPass(RenderGraph& graph, const RayTracingScene& rtScene, uint32_t skyCubeSrv,
		uint32_t fallbackShSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance)
	{
		if (!_pending || !rtScene.IsReady() || !_pipeline.IsValid())
		{
			return; // 要求は RT シーンが ready になるフレームまで持ち越す
		}
		_pending = false;

		shadergen::gProbeBakeCB constants{};
		constants.probePosition = _position;
		constants.tlasIndex = rtScene.TlasSrv();
		constants.shadeTableIndex = rtScene.ShadeTableSrv();
		constants.shadeTableOffset = rtScene.ShadeTableOffsetBytes();
		constants.outputUavIndex = _device.GetUavIndex(_shBuffer);
		constants.skyCubeIndex = skyCubeSrv;
		constants.fallbackShIndex = fallbackShSrv;
		constants.raysPerThread = 64; // 256 スレッド × 64 = 16384 レイ
		constants.maxRayDistance = 500.0f;
		constants.sunDirection = sunDirection;
		constants.sunIlluminance = sunIlluminance;

		struct ProbeBakePassData final
		{
		};
		(void)graph.AddComputePass<ProbeBakePassData>(
			u8"ProbeBake",
			[&](RenderGraphBuilder& builder, ProbeBakePassData&)
			{
				builder.SideEffect(); // 出力 SH は永続バッファ(グラフ外リソース)
			},
			[device = &_device, pipeline = _pipeline, constants](
				const RenderGraphRegistry&, const ProbeBakePassData&, rhi::CommandContext& commandContext)
			{
				// 前フレームまでのライティング読み(SRV)と直列化してから UAV へ書く。
				commandContext.Barrier(rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::UavCompute);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
				// 同フレームのライティング(ピクセル)が読めるように可視化。
				commandContext.Barrier(rhi::PipelineAccess::UavCompute,
					rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute);
			});

		_ready = true; // このフレームのライティングから差し替え可能(パスは lighting より先に積まれる)

		ZEN_LOG(LogProbeBake, Info,
			u8"[GI] プローブベイク実行: pos=({X}, {Y}, {Z}) rays={Rays} sky={Sky} fallbackSh={Fallback}"
			u8"(確認: r.DebugView 11=アンビエントSH / gi.clearprobe で空へ戻す)",
			_position.GetX(), _position.GetY(), _position.GetZ(),
			256u * constants.raysPerThread,
			skyCubeSrv != 0xFFFFFFFFu ? 1 : 0, fallbackShSrv != 0xFFFFFFFFu ? 1 : 0);
	}

	void ProbeBakePass::RequestVolumeBake(const Vector3f& boundsMin, const Vector3f& boundsMax, float spacing)
	{
		spacing = (spacing > 0.05f) ? spacing : 1.5f;

		const float size[3]{
			(std::max)(boundsMax.GetX() - boundsMin.GetX(), 0.1f),
			(std::max)(boundsMax.GetY() - boundsMin.GetY(), 0.1f),
			(std::max)(boundsMax.GetZ() - boundsMin.GetZ(), 0.1f) };

		// counts = ceil(size/spacing)+1(端点含む)。総数が上限を超えたら spacing を広げて再計算。
		uint32_t counts[3]{};
		for (int attempt{ 0 }; attempt < 16; ++attempt)
		{
			uint64_t total{ 1 };
			for (int axis{ 0 }; axis < 3; ++axis)
			{
				const uint32_t n{ static_cast<uint32_t>(std::ceil(size[axis] / spacing)) + 1u };
				counts[axis] = (std::min)((std::max)(n, 2u), kMaxProbesPerAxis);
				total *= counts[axis];
			}
			if (total <= kMaxTotalProbes)
			{
				break;
			}
			spacing *= 1.3f;
		}

		// 同一グリッドの再ベイクなら front を生かしたまま(照明は旧結果で継続)、hit の間接光源にも使う
		// =多バウンス収束。グリッドが変わる場合は front も無効(完了まで空 SH フォールバック)。
		const uint32_t total{ counts[0] * counts[1] * counts[2] };
		const bool sameGrid{ _volumeReady
			&& _gridCounts[0] == counts[0] && _gridCounts[1] == counts[1] && _gridCounts[2] == counts[2]
			&& _gridOrigin.GetX() == boundsMin.GetX() && _gridOrigin.GetY() == boundsMin.GetY()
			&& _gridOrigin.GetZ() == boundsMin.GetZ() && _gridSpacing.GetX() == spacing };

		_gridOrigin = boundsMin;
		_gridSpacing = Vector3f{ spacing, spacing, spacing };
		_gridCounts[0] = counts[0];
		_gridCounts[1] = counts[1];
		_gridCounts[2] = counts[2];
		_volumeTotalProbes = total;
		_volumeNextProbe = 0;
		_volumeBaking = true;
		_volumeReady = sameGrid; // 同一グリッドなら front の照明を維持したまま back を焼く

		// アトラス(ピンポン 2 枚)を容量不足なら作り直す(各プローブ数×144B)。
		if (!_volumeAtlases[0].IsValid() || _volumeCapacityProbes < _volumeTotalProbes)
		{
			for (rhi::BufferHandle& atlas : _volumeAtlases)
			{
				if (atlas.IsValid()) { _device.DestroyBuffer(atlas); }
			}
			_volumeCapacityProbes = _volumeTotalProbes;
			rhi::BufferDesc atlasDesc{};
			atlasDesc.sizeInBytes = static_cast<uint64_t>(_volumeCapacityProbes) * 144ull;
			atlasDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
			atlasDesc.memory = rhi::MemoryAccess::GpuOnly;
			atlasDesc.debugName = u8"ProbeVolumeShAtlasA";
			_volumeAtlases[0] = _device.CreateBuffer(atlasDesc);
			atlasDesc.debugName = u8"ProbeVolumeShAtlasB";
			_volumeAtlases[1] = _device.CreateBuffer(atlasDesc);
			_volumeReady = false; // 作り直し=front の中身も消えた
		}

		ZEN_LOG(LogProbeBake, Info,
			u8"[GI] ボリュームベイク開始: origin=({X}, {Y}, {Z}) spacing={Spacing} grid={Gx}x{Gy}x{Gz}={Total} probes"
			u8"({PerFrame}/frame でタイムスライス)",
			_gridOrigin.GetX(), _gridOrigin.GetY(), _gridOrigin.GetZ(), spacing,
			counts[0], counts[1], counts[2], _volumeTotalProbes, kProbesPerFrame);
	}

	void ProbeBakePass::AddVolumePass(RenderGraph& graph, const RayTracingScene& rtScene, uint32_t skyCubeSrv,
		uint32_t fallbackShSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance)
	{
		if (!_volumeBaking || !rtScene.IsReady() || !_volumePipeline.IsValid() || !_volumeAtlases[0].IsValid())
		{
			return; // 要求は RT シーンが ready になるフレームまで持ち越す
		}
		const uint32_t backIndex{ 1u - _volumeFront };

		const uint32_t probesThisFrame{ (std::min)(kProbesPerFrame, _volumeTotalProbes - _volumeNextProbe) };

		shadergen::gProbeBakeCB constants{};
		constants.tlasIndex = rtScene.TlasSrv();
		constants.shadeTableIndex = rtScene.ShadeTableSrv();
		constants.shadeTableOffset = rtScene.ShadeTableOffsetBytes();
		constants.outputUavIndex = _device.GetUavIndex(_volumeAtlases[backIndex]);
		constants.skyCubeIndex = skyCubeSrv;
		constants.fallbackShIndex = fallbackShSrv;
		constants.raysPerThread = 64; // 256 スレッド × 64 = 16384 レイ/プローブ
		constants.maxRayDistance = 500.0f;
		constants.firstProbeIndex = _volumeNextProbe;
		constants.sunDirection = sunDirection;
		constants.probeTotalCount = _volumeTotalProbes;
		constants.sunIlluminance = sunIlluminance;
		constants.gridOriginWs = _gridOrigin;
		constants.gridCountX = _gridCounts[0];
		constants.gridSpacingWs = _gridSpacing;
		constants.gridCountY = _gridCounts[1];
		constants.gridCountZ = _gridCounts[2];
		// 前回ボリューム(front)が同一グリッドで有効なら hit の間接光源に=多バウンス収束。
		constants.fallbackVolumeIndex = _volumeReady
			? _device.GetSrvIndex(_volumeAtlases[_volumeFront]) : 0xFFFFFFFFu;

		struct ProbeVolumeBakePassData final
		{
		};
		(void)graph.AddComputePass<ProbeVolumeBakePassData>(
			u8"ProbeVolumeBake",
			[&](RenderGraphBuilder& builder, ProbeVolumeBakePassData&)
			{
				builder.SideEffect(); // アトラスは永続バッファ(グラフ外リソース)
			},
			[device = &_device, pipeline = _volumePipeline, constants, probesThisFrame](
				const RenderGraphRegistry&, const ProbeVolumeBakePassData&, rhi::CommandContext& commandContext)
			{
				// 前フレームまでの読み(SRV)と直列化してから UAV へ書く。
				commandContext.Barrier(rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::UavCompute);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(probesThisFrame, 1, 1); // 1 グループ = 1 プローブ
				commandContext.Barrier(rhi::PipelineAccess::UavCompute,
					rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute);
			});

		_volumeNextProbe += probesThisFrame;
		if (_volumeNextProbe >= _volumeTotalProbes)
		{
			_volumeBaking = false;
			_volumeFront = backIndex; // 完成した back を消費側へスワップ
			_volumeReady = true;
			ZEN_LOG(LogProbeBake, Info,
				u8"[GI] ボリュームベイク完了: {Total} probes(拡散アンビエントへ適用。gi.bakevolume を重ねると多バウンス収束・gi.clearprobe で解除)",
				_volumeTotalProbes);
		}
	}

	RGTextureHandle ProbeBakePass::AddDebugSpheresPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view)
	{
		if (!_volumeAtlases[0].IsValid() || _volumeTotalProbes == 0 || !_debugSpheresPipeline.IsValid())
		{
			return sceneColor; // 一度も gi.bakevolume していない
		}

		// カメラ基底(viewToWorld の列)。ビルボードと可視半球法線に使う。
		const Matrix44f viewToWorld{ view.WorldToView().InverseFast() };
		float m[16];
		std::memcpy(m, &viewToWorld, sizeof(m));
		const Vector3f cameraRight{ m[0], m[1], m[2] };
		const Vector3f cameraUp{ m[4], m[5], m[6] };
		const Vector3f cameraBack{ m[8], m[9], m[10] }; // +Z 列 = 視線の逆

		// 球の半径 = プローブ間隔の 12%(格子として読める大きさ)。
		const float minSpacing{ (std::min)(_gridSpacing.GetX(), (std::min)(_gridSpacing.GetY(), _gridSpacing.GetZ())) };
		const float sphereRadius{ (std::max)(minSpacing * 0.12f, 0.03f) };

		shadergen::gGiProbeDebugCB constants{};
		constants.gridOriginWs = _gridOrigin;
		constants.gridCountX = _gridCounts[0];
		constants.gridSpacingWs = _gridSpacing;
		constants.gridCountY = _gridCounts[1];
		constants.gridCountZ = _gridCounts[2];
		// ベイク中は書き込み中の back(進捗が見える)、完了後は front を表示する。
		constants.atlasIndex = _device.GetSrvIndex(_volumeAtlases[_volumeBaking ? (1u - _volumeFront) : _volumeFront]);
		constants.sphereRadiusWs = sphereRadius;
		constants.cameraRightWs = cameraRight;
		constants.cameraUpWs = cameraUp;
		constants.cameraBackWs = cameraBack;

		struct ProbeDebugPassData final
		{
			RGTextureHandle depth{};
			RGTextureHandle output{};
		};
		const ProbeDebugPassData& pass{ graph.AddRasterPass<ProbeDebugPassData>(
			u8"GiProbeDebug",
			[&](RenderGraphBuilder& builder, ProbeDebugPassData& passData)
			{
				// シーン深度を Load でターゲットに(デバッグ球の深度も書く=球同士の遮蔽が正しくなる。
				// readOnly の UseDepthTarget は未完成機能のため write 宣言=VelocityPass と同じ規約)。
				passData.depth = builder.UseDepthTarget(sceneDepth, rhi::DepthStencilTargetAction::Load_Store);
				passData.output = builder.UseColorTarget(sceneColor, rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _debugSpheresPipeline, viewConstantsVa = view.ViewConstants(),
				constants, probeCount = _volumeTotalProbes](
				const RenderGraphRegistry&, const ProbeDebugPassData&, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: PerView(viewProj)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(probeCount * 6, 1, 0, 0); // 6 頂点 × プローブ数のビルボード
			}) };
		return pass.output;
	}
}
