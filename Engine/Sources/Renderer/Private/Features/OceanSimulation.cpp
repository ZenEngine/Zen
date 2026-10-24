#include <ZnRenderer/OceanSimulation.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cmath>

#include <Passes/OceanSpectrum.CsOceanInitialSpectrum.g.h>
#include <Passes/OceanFft.CsOceanFinalize.g.h>
#include <Passes/OceanFoam.CsOceanFoamSim.g.h>

namespace zen
{
	namespace oceangen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogOcean, Info, All);

		constexpr rhi::PipelineAccess kComputeSteadyAccess{ rhi::PipelineAccess::SrvCompute };
		constexpr uint32_t kInvalidUav{ 0xFFFFFFFFu };
		constexpr float kOceanCascadePi{ 3.14159265358979323846f };

		struct OceanTexturePassData final
		{
			RGTextureSRV src{};
			RGTextureUAV dst{};
		};

		/** CS 1 個ぶんのパス(src を読み dst を書く)。定数の SRV/UAV index は実行時に充填。 */
		void AddTexturePass(RenderGraph& graph, rhi::Device& device, const char8_t* name, const rhi::PipelineHandle pipeline,
			const RGTextureSRV src, const RGTextureUAV dst, const rhi::PipelineAccess readAccess,
			oceangen::gOceanFftCB constants, const uint32_t groupsX, const uint32_t groupsY)
		{
			(void)graph.AddComputePass<OceanTexturePassData>(name,
				[&](ComputePassBuilder& builder, OceanTexturePassData& data)
				{
					data.src = builder.Read(src, readAccess);
					data.dst = builder.Write(dst);
				},
				[device = &device, pipeline, constants, groupsX, groupsY](
					const RenderGraphRegistry& registry, const OceanTexturePassData& data, rhi::CommandContext& commandContext) mutable
				{
					constants.srcSrv = registry.GetSrvIndex(data.src);
					constants.dstUav = registry.GetUavIndex(data.dst);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(groupsX, groupsY, 1);
				});
		}
	}

	uint32_t OceanSimulation::MipCountForResolution(const uint32_t resolution) noexcept
	{
		uint32_t count{ 1 };
		for (uint32_t size = resolution; size > 2; size >>= 1)
		{
			++count;
		}
		return count; // 128→7 / 256→8 / 512→9(最終 mip = 2×2)
	}

	uint32_t OceanSimulation::SanitizeResolution(const uint32_t resolution) noexcept
	{
		if (resolution <= 128)
		{
			return 128;
		}
		if (resolution <= 256)
		{
			return 256;
		}
		return 512;
	}

	OceanSpectrumSettings OceanSimulation::CascadeSpectrum(const OceanSpectrumSettings& base, const uint32_t cascade) noexcept
	{
		// カスケード長は非整数比(タイル周期の整列 = 二重タイリングの可視化を防ぐ)。
		// 帯域はハード分割: 境界 λ = L0/12(≈21m)と L0/60(≈4.3m)。カスケード 2 の上限は
		// 自身の Nyquist × 0.9(格子端のエイリアスを避ける)。窓はエネルギーを二重計上しない。
		// カスケード 3(うねり)= L0×4.73(≈1211m。テクセル 4.7m)が λ ≥ L0/2(128m)を持つ。旧 3 本では
		// λ > 256m が 1 パッチに 1 周期未満で周期性が見え、Storm(λp ≈ 200m)や うねり成分が表現できなかった。
		OceanSpectrumSettings s{ base };
		const float l0{ base.patchLength };
		const float kb0{ 2.0f * kOceanCascadePi / (l0 / 2.0f) };
		const float kb1{ 2.0f * kOceanCascadePi / (l0 / 12.0f) };
		const float kb2{ 2.0f * kOceanCascadePi / (l0 / 60.0f) };
		switch (cascade)
		{
		case 3:
			s.patchLength = l0 * 4.73f;
			s.kMin = 0.0f;
			s.kMax = kb0;
			s.seed = base.seed + 307u;
			s.resolution = CascadeResolution(base.resolution, 3); // うねりは N/4(振幅上限・傾き分散表・H0 も同じ格子で)
			break;
		case 0:
			s.kMin = kb0;
			s.kMax = kb1;
			break;
		case 1:
			s.patchLength = l0 / 4.13f;
			s.kMin = kb1;
			s.kMax = kb2;
			s.seed = base.seed + 101u;
			break;
		default:
			s.patchLength = l0 / 16.9f;
			s.kMin = kb2;
			s.kMax = 0.9f * kOceanCascadePi * static_cast<float>(base.resolution) / s.patchLength; // 0.9×Nyquist
			s.seed = base.seed + 211u;
			break;
		}
		return s;
	}

	OceanSimulation::OceanSimulation(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeCompute{ [&](const char* shader, const char* entry, const char8_t* debugName) {
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(shader, entry);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		} };
		_initialSpectrumPipeline = makeCompute("Passes.OceanSpectrum", "CsOceanInitialSpectrum", u8"OceanInitialSpectrum");
		_timeSpectrumPipeline = makeCompute("Passes.OceanSpectrum", "CsOceanTimeSpectrum", u8"OceanTimeSpectrum");
		_ifftRowsPipeline = makeCompute("Passes.OceanFft", "CsOceanIfftRows", u8"OceanIfftRows");
		_ifftColsPipeline = makeCompute("Passes.OceanFft", "CsOceanIfftCols", u8"OceanIfftCols");
		_finalizePipeline = makeCompute("Passes.OceanFft", "CsOceanFinalize", u8"OceanFinalize");
		_velocityFinalizePipeline = makeCompute("Passes.OceanFft", "CsOceanVelocityFinalize", u8"OceanVelocityFinalize");
		_mipPipeline = makeCompute("Passes.OceanFft", "CsOceanMip", u8"OceanMip");
		_mipChainPipeline = makeCompute("Passes.OceanFft", "CsOceanMipChain", u8"OceanMipChain");
		_foamSimPipeline = makeCompute("Passes.OceanFoam", "CsOceanFoamSim", u8"OceanFoamSim");
		_foamMipPipeline = makeCompute("Passes.OceanFoam", "CsOceanFoamMip", u8"OceanFoamMip");
		_settings.spectrum.resolution = SanitizeResolution(_settings.spectrum.resolution);
		CreateTextures();
		UpdateBounds();
	}

	OceanSimulation::~OceanSimulation()
	{
		DestroyTextures();
	}

	bool OceanSimulation::SetSettings(const OceanSimulationSettings& settings)
	{
		OceanSimulationSettings next{ settings };
		next.spectrum.resolution = SanitizeResolution(next.spectrum.resolution);
		next.spectrum.patchLength = (std::max)(next.spectrum.patchLength, 1.0f);
		const float dirLen{ std::sqrt(next.spectrum.windDirX * next.spectrum.windDirX + next.spectrum.windDirZ * next.spectrum.windDirZ) };
		if (dirLen > 1e-6f)
		{
			next.spectrum.windDirX /= dirLen;
			next.spectrum.windDirZ /= dirLen;
		}
		else
		{
			next.spectrum.windDirX = 1.0f;
			next.spectrum.windDirZ = 0.0f;
		}
		if (next == _settings)
		{
			return false;
		}
		const bool resolutionChanged{ next.spectrum.resolution != _settings.spectrum.resolution };
		const bool spectrumChanged{ !(next.spectrum == _settings.spectrum) };
		_settings = next;
		if (resolutionChanged)
		{
			DestroyTextures();
			CreateTextures();
		}
		if (spectrumChanged)
		{
			_h0Dirty = true;
			_phaseValid = false;       // ω が変わり得る(patchLength/N)= 位相を絶対時間から取り直す
			_foamHistoryValid = false; // 波が変わる = 泡の履歴も無効
		}
		UpdateBounds();
		return true;
	}

	void OceanSimulation::UpdateBounds()
	{
		// 全カスケードの合算(各カスケードは自分の帯域窓の 6σ)。傾き分散表(有効 roughness 用)は A² 込み。
		double height{ 0.0 };
		double heightWind{ 0.0 };
		double horizontal{ 0.0 };
		const float amplitude2{ _settings.amplitude * _settings.amplitude };
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			const OceanSpectrumSettings cascade{ CascadeSpectrum(_settings.spectrum, c) };
			const OceanSpectrumStatistics stats{ EstimateOceanSpectrumStatistics(cascade) }; // 1 パス(設定変更時の CPU 停止を短く)
			const OceanAmplitudeBounds& bounds{ stats.bounds };
			height += bounds.height;
			if (c != 3)
			{
				heightWind += bounds.height;
			}
			horizontal += bounds.horizontal;
			_slopeResidual[c] = stats.slope;
			for (float& residual : _slopeResidual[c].residualAlong)
			{
				residual *= amplitude2;
			}
			for (float& residual : _slopeResidual[c].residualAcross)
			{
				residual *= amplitude2;
			}
			_slopeResidual[c].total *= amplitude2;
		}
		_heightBound = (std::max)(static_cast<float>(height) * std::fabs(_settings.amplitude), 0.05f);
		_heightBoundWind = (std::max)(static_cast<float>(heightWind) * std::fabs(_settings.amplitude), 0.05f);
		_horizontalBound = (std::max)(static_cast<float>(horizontal) * std::fabs(_settings.choppiness), 0.05f);
	}

	void OceanSimulation::CreateTextures()
	{
		const uint32_t n{ _settings.spectrum.resolution };
		const auto make{ [&](const uint32_t size, const rhi::TextureFormat format, const uint8_t mips, const char8_t* name) {
			rhi::TextureCreateDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.format = format;
			desc.numMipLevels = mips;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = name;
			return _device.CreateTexture(desc);
		} };
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			const uint32_t nc{ CascadeResolution(n, c) };
			const uint8_t mips{ static_cast<uint8_t>(MipCountForResolution(nc)) };
			_h0[c] = make(nc, rhi::TextureFormat::R32G32B32A32_Float, 1, u8"OceanH0");
			_phase[c] = make(nc, rhi::TextureFormat::R32_Float, 1, u8"OceanPhase");
			_displacement[c] = make(nc, rhi::TextureFormat::R16G16B16A16_Float, mips, u8"OceanDisplacement");
			_derivs[c] = make(nc, rhi::TextureFormat::R16G16B16A16_Float, mips, u8"OceanDerivs");
			_displacementSrv[c] = _device.GetSrvIndex(_displacement[c]);
			_derivsSrv[c] = _device.GetSrvIndex(_derivs[c]);
		}
		for (uint32_t i = 0; i < 4; ++i)
		{
			_spectrum[i] = make(n, rhi::TextureFormat::R32G32_Float, 1, u8"OceanSpectrumZ");
		}
		_spectrumVel = make(n, rhi::TextureFormat::R32G32_Float, 1, u8"OceanSpectrumVel");
		_scratch = make(n, rhi::TextureFormat::R32G32_Float, 1, u8"OceanFftScratch");
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			_velocity[c] = make(CascadeResolution(n, c), rhi::TextureFormat::R16G16_Float, 1, u8"OceanVelocity");
			_velocitySrv[c] = _device.GetSrvIndex(_velocity[c]);
		}
		const uint8_t foamMips{ static_cast<uint8_t>(MipCountForResolution(kFoamResolution)) };
		for (uint32_t i = 0; i < 2; ++i)
		{
			_foam[i] = make(kFoamResolution, rhi::TextureFormat::R16_Float, foamMips, u8"OceanFoam");
			_foamSrv[i] = _device.GetSrvIndex(_foam[i]);
		}
		_h0Dirty = true;
		_phaseValid = false;
		_texturesWritten = false;
		_foamHistoryValid = false;
		++_textureGeneration;
		ZEN_LOG(LogOcean, Info, u8"海洋シミュレーションのテクスチャを生成: N={N} ×{Cascades} カスケード", n, kCascadeCount);
	}

	void OceanSimulation::DestroyTextures()
	{
		const auto destroy{ [&](rhi::TextureHandle& handle) {
			if (handle.IsValid())
			{
				_device.DestroyTexture(handle);
				handle = {};
			}
		} };
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			destroy(_h0[c]);
			destroy(_phase[c]);
			destroy(_displacement[c]);
			destroy(_derivs[c]);
			_displacementSrv[c] = 0;
			_derivsSrv[c] = 0;
		}
		for (uint32_t i = 0; i < 4; ++i)
		{
			destroy(_spectrum[i]);
		}
		destroy(_spectrumVel);
		destroy(_scratch);
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			destroy(_velocity[c]);
			_velocitySrv[c] = 0;
		}
		for (uint32_t i = 0; i < 2; ++i)
		{
			destroy(_foam[i]);
			_foamSrv[i] = 0;
		}
	}

	void OceanSimulation::AddIfft2DPasses(RenderGraph& graph, const RGTextureHandle inOut, const RGTextureHandle scratch, const uint32_t resolution)
	{
		oceangen::gOceanFftCB constants{};
		constants.resolution = resolution;
		AddTexturePass(graph, _device, u8"OceanIfftRows", _ifftRowsPipeline,
			graph.CreateSRV(inOut), graph.CreateUAV(scratch), kComputeSteadyAccess, constants, resolution, 1);
		AddTexturePass(graph, _device, u8"OceanIfftCols", _ifftColsPipeline,
			graph.CreateSRV(scratch), graph.CreateUAV(inOut), kComputeSteadyAccess, constants, resolution, 1);
	}

	void OceanSimulation::AddFinalizePasses(RenderGraph& graph, const RGTextureHandle z0, const RGTextureHandle z1,
		const RGTextureHandle z2, const RGTextureHandle z3, const RGTextureHandle displacement, const RGTextureHandle derivs,
		const uint32_t resolution, const float amplitude, const float choppiness)
	{
		const uint32_t groups{ (resolution + 7) / 8 };
		oceangen::gOceanFftCB constants{};
		constants.resolution = resolution;
		constants.amplitude = amplitude;
		constants.choppiness = choppiness;
		struct FinalizePassData final
		{
			RGTextureSRV z0{};
			RGTextureSRV z1{};
			RGTextureSRV z2{};
			RGTextureSRV z3{};
			RGTextureUAV displacement{};
			RGTextureUAV derivs{};
		};
		(void)graph.AddComputePass<FinalizePassData>(u8"OceanFinalize",
			[&](ComputePassBuilder& builder, FinalizePassData& data)
			{
				data.z0 = builder.Read(graph.CreateSRV(z0), kComputeSteadyAccess);
				data.z1 = builder.Read(graph.CreateSRV(z1), kComputeSteadyAccess);
				data.z2 = builder.Read(graph.CreateSRV(z2), kComputeSteadyAccess);
				data.z3 = builder.Read(graph.CreateSRV(z3), kComputeSteadyAccess);
				data.displacement = builder.Write(graph.CreateUAV(displacement, RGTextureSubresourceRange::Mip(0)));
				data.derivs = builder.Write(graph.CreateUAV(derivs, RGTextureSubresourceRange::Mip(0)));
			},
			[device = &_device, pipeline = _finalizePipeline, constants, groups](
				const RenderGraphRegistry& registry, const FinalizePassData& data, rhi::CommandContext& commandContext) mutable
			{
				constants.srcSrv = registry.GetSrvIndex(data.z0);
				constants.srcSrv1 = registry.GetSrvIndex(data.z1);
				constants.srcSrv2 = registry.GetSrvIndex(data.z2);
				constants.srcSrv3 = registry.GetSrvIndex(data.z3);
				constants.dstUav = registry.GetUavIndex(data.displacement);
				constants.dstUav1 = registry.GetUavIndex(data.derivs);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(groups, groups, 1);
			});
	}

	void OceanSimulation::AddMipPasses(RenderGraph& graph, const RGTextureHandle texture, const uint32_t resolution)
	{
		// 1 dispatch = 5 段(CsOceanMipChain。groupshared 縮約)。N=512 の 8 段は 2 回、N=256 の 7 段も 2 回、N=128 の 6 段は 2 回。
		// 旧 1 段 1 dispatch(8 段 × 4 カスケード × 2 枚 = 64 回)は dispatch+バリアだけで 0.27ms かかっていた。
		const uint32_t mipCount{ MipCountForResolution(resolution) };
		constexpr uint32_t kLevelsPerDispatch{ 5 };
		for (uint32_t firstMip = 1; firstMip < mipCount; firstMip += kLevelsPerDispatch)
		{
			const uint32_t levels{ (std::min)(kLevelsPerDispatch, mipCount - firstMip) };
			const uint32_t size0{ (std::max)(resolution >> firstMip, 1u) };
			struct MipChainData final
			{
				RGTextureSRV src{};
				RGTextureUAV dst[kLevelsPerDispatch]{};
			};
			oceangen::gOceanFftCB constants{};
			constants.resolution = resolution;
			constants.mipSize = size0;
			constants.mipCount = levels;
			const uint32_t groups{ (size0 + 15) / 16 };
			(void)graph.AddComputePass<MipChainData>(u8"OceanMipChain",
				[&](ComputePassBuilder& builder, MipChainData& data)
				{
					data.src = builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(firstMip - 1))),
						kComputeSteadyAccess);
					for (uint32_t i = 0; i < levels; ++i)
					{
						data.dst[i] = builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(firstMip + i))));
					}
				},
				[device = &_device, pipeline = _mipChainPipeline, constants, levels, groups](
					const RenderGraphRegistry& registry, const MipChainData& data, rhi::CommandContext& commandContext) mutable
				{
					constants.srcSrv = registry.GetSrvIndex(data.src);
					const uint32_t uav0{ registry.GetUavIndex(data.dst[0]) };
					constants.dstUav = uav0;
					constants.dstUav1 = levels > 1 ? registry.GetUavIndex(data.dst[1]) : uav0;
					constants.dstUav2 = levels > 2 ? registry.GetUavIndex(data.dst[2]) : uav0;
					constants.dstUav3 = levels > 3 ? registry.GetUavIndex(data.dst[3]) : uav0;
					constants.dstUav4 = levels > 4 ? registry.GetUavIndex(data.dst[4]) : uav0;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(groups, groups, 1);
				});
		}
	}

	void OceanSimulation::AddPasses(RenderGraph& graph, const double timeSeconds, const float cameraX, const float cameraZ)
	{
		const rhi::PipelineAccess computeCurrent{ _texturesWritten ? kComputeSteadyAccess : rhi::PipelineAccess::Undefined };
		const rhi::PipelineAccess outputCurrent{ _texturesWritten ? kOutputSteadyAccess : rhi::PipelineAccess::Undefined };
		const auto importCompute{ [&](const char8_t* name, const rhi::TextureHandle texture) {
			return graph.ImportTexture(name, texture, _device.GetTextureDesc(texture), computeCurrent, kComputeSteadyAccess);
		} };
		const auto importOutput{ [&](const char8_t* name, const rhi::TextureHandle texture) {
			return graph.ImportTexture(name, texture, _device.GetTextureDesc(texture), outputCurrent, kOutputSteadyAccess);
		} };

		RGTextureHandle h0[kCascadeCount]{};
		RGTextureHandle phase[kCascadeCount]{};
		RGTextureHandle spectrum[4]{};
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			h0[c] = importCompute(u8"OceanH0", _h0[c]);
			phase[c] = importCompute(u8"OceanPhase", _phase[c]);
			_displacementHandle[c] = importOutput(u8"OceanDisplacement", _displacement[c]);
			_derivsHandle[c] = importOutput(u8"OceanDerivs", _derivs[c]);
		}
		for (uint32_t i = 0; i < 4; ++i)
		{
			spectrum[i] = importCompute(u8"OceanSpectrumZ", _spectrum[i]);
		}
		const RGTextureHandle spectrumVel{ importCompute(u8"OceanSpectrumVel", _spectrumVel) };
		const RGTextureHandle scratch{ importCompute(u8"OceanFftScratch", _scratch) };
		RGTextureHandle velocity[kCascadeCount]{};
		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			velocity[c] = importCompute(u8"OceanVelocity", _velocity[c]);
		}
		const uint32_t foamPrevIndex{ _foamIndex };
		const uint32_t foamNextIndex{ _foamIndex ^ 1u };
		const RGTextureHandle foamPrev{ importOutput(u8"OceanFoamPrev", _foam[foamPrevIndex]) };
		const RGTextureHandle foamNext{ importOutput(u8"OceanFoam", _foam[foamNextIndex]) };
		_texturesWritten = true;

		// foam の dt。時間停止(dt ≤ 0)や巻き戻しは履歴を**保持**(dt = 0 = 移流 0・減衰 1・source 0)、
		// ヒッチ(> 0.1s)は dt をクランプして進める。履歴を捨てるのは解像度/スペクトル変更だけ
		// (旧実装は dt ≤ 0 を毎フレームリセットしていたので、エディタの時間停止中に泡が消えた)。
		// 波の位相と泡は**同じ時間軸**で進める(別々にクランプすると泡が波頭から滑る): 有限で 0 ≤ dt ≤ 0.5s なら
		// 両方とも dt だけ進む(dt = 0 = 時間停止 = 両方保持)。巻き戻し / 非有限は「時間ジャンプ」= 位相は絶対時間から
		// 取り直し、泡履歴は捨てる。0.5s 超の**前進**ヒッチ(窓ドラッグ/シェーダコンパイル/ロード)は位相だけ絶対時間へ
		// 再同期し、泡は 0.5s ぶん進めて**保持**する(旧実装は泡を全消去していたので、ヒッチのたびに泡が消えて数秒かけて
		// 再蓄積した。泡が波頭から最大 0.5s ずれるが減衰で数秒以内に収束する方が目立たない)。
		const double rawDtD{ timeSeconds - _lastTimeSeconds };
		_lastTimeSeconds = timeSeconds;
		const float rawDt{ static_cast<float>(rawDtD) };
		const bool timeJump{ !std::isfinite(rawDt) || rawDt < 0.0f };
		const bool forwardHitch{ !timeJump && rawDt > 0.5f };
		const float dt{ timeJump ? 0.0f : (forwardHitch ? 0.5f : rawDt) };
		const bool foamReset{ !_foamHistoryValid || timeJump };
		const bool phaseReset{ !_phaseValid || _h0Dirty || timeJump || forwardHitch };
		const float phaseDt{ dt };
		_phaseValid = true;
		// クリップマップ窓: カメラ XZ を中心にテクセル整列(前フレーム窓は履歴の有効範囲)。
		const float texel{ kFoamCoverageMeters / static_cast<float>(kFoamResolution) };
		const float prevOriginX{ _foamOriginX };
		const float prevOriginZ{ _foamOriginZ };
		_foamOriginX = std::floor((cameraX - kFoamCoverageMeters * 0.5f) / texel) * texel;
		_foamOriginZ = std::floor((cameraZ - kFoamCoverageMeters * 0.5f) / texel) * texel;
		_foamHistoryValid = true;

		for (uint32_t c = 0; c < kCascadeCount; ++c)
		{
			const OceanSpectrumSettings cascade{ CascadeSpectrum(_settings.spectrum, c) };
			const uint32_t nc{ cascade.resolution }; // カスケード別 N(うねりは N/4)
			const uint32_t groups{ (nc + 7) / 8 };
			oceangen::gOceanSpectrumCB spectrumConstants{};
			spectrumConstants.resolution = nc;
			spectrumConstants.seed = cascade.seed;
			spectrumConstants.patchLength = cascade.patchLength;
			spectrumConstants.windSpeed = cascade.windSpeed;
			spectrumConstants.windDirX = cascade.windDirX;
			spectrumConstants.windDirZ = cascade.windDirZ;
			spectrumConstants.fetch = cascade.fetch;
			// 絶対時間は位相の再初期化(reset)にだけ使う。float 化の前に折り返す(16384s ≈ 4.5h: ulp 2ms・ω 12rad/s で 0.02rad)。
			// 以降は per-texel の dt 積算なので折り返し境界を跨いでも連続(次の reset 時にだけ位相の基準が変わる)。
			spectrumConstants.time = static_cast<float>(std::fmod(timeSeconds, 16384.0));
			spectrumConstants.kMin = cascade.kMin;
			spectrumConstants.kMax = cascade.kMax;
			spectrumConstants.swell = cascade.swell;
			spectrumConstants.swellWavelength = cascade.swellWavelength;
			spectrumConstants.swellDirX = cascade.swellDirX;
			spectrumConstants.swellDirZ = cascade.swellDirZ;
			spectrumConstants.deltaTime = phaseDt;
			spectrumConstants.resetPhase = phaseReset ? 1u : 0u;

			// ---- H0(設定変更時のみ)----
			if (_h0Dirty)
			{
				struct H0PassData final
				{
					RGTextureUAV dst{};
				};
				(void)graph.AddComputePass<H0PassData>(u8"OceanInitialSpectrum",
					[&](ComputePassBuilder& builder, H0PassData& data)
					{
						data.dst = builder.Write(graph.CreateUAV(h0[c]));
					},
					[device = &_device, pipeline = _initialSpectrumPipeline, spectrumConstants, groups](
						const RenderGraphRegistry& registry, const H0PassData& data, rhi::CommandContext& commandContext) mutable
					{
						spectrumConstants.h0Uav = registry.GetUavIndex(data.dst);
						commandContext.SetPipeline(pipeline);
						UploadPassConstants(*device, commandContext, spectrumConstants);
						commandContext.Dispatch(groups, groups, 1);
					});
			}

			// ---- 時間発展 → z0..z3(+ カスケード 0 は z4 = 表面速度)----
			const bool wantsVelocity{ true }; // 全カスケードの表面速度(foam 移流の合成用)
			{
				struct TimePassData final
				{
					RGTextureSRV h0{};
					RGTextureUAV phase{};
					RGTextureUAV z[4]{};
					RGTextureUAV velocity{};
					bool wantsVelocity{ false };
				};
				(void)graph.AddComputePass<TimePassData>(u8"OceanTimeSpectrum",
					[&](ComputePassBuilder& builder, TimePassData& data)
					{
						data.h0 = builder.Read(graph.CreateSRV(h0[c]), kComputeSteadyAccess);
						data.phase = builder.Write(graph.CreateUAV(phase[c]));
						for (uint32_t i = 0; i < 4; ++i)
						{
							data.z[i] = builder.Write(graph.CreateUAV(spectrum[i]));
						}
						if (wantsVelocity)
						{
							data.velocity = builder.Write(graph.CreateUAV(spectrumVel));
						}
						data.wantsVelocity = wantsVelocity;
					},
					[device = &_device, pipeline = _timeSpectrumPipeline, spectrumConstants, groups](
						const RenderGraphRegistry& registry, const TimePassData& data, rhi::CommandContext& commandContext) mutable
					{
						spectrumConstants.h0Srv = registry.GetSrvIndex(data.h0);
						spectrumConstants.phaseUav = registry.GetUavIndex(data.phase);
						spectrumConstants.spectrum0Uav = registry.GetUavIndex(data.z[0]);
						spectrumConstants.spectrum1Uav = registry.GetUavIndex(data.z[1]);
						spectrumConstants.spectrum2Uav = registry.GetUavIndex(data.z[2]);
						spectrumConstants.spectrum3Uav = registry.GetUavIndex(data.z[3]);
						spectrumConstants.velocityUav = data.wantsVelocity ? registry.GetUavIndex(data.velocity) : kInvalidUav;
						commandContext.SetPipeline(pipeline);
						UploadPassConstants(*device, commandContext, spectrumConstants);
						commandContext.Dispatch(groups, groups, 1);
					});
			}

			// ---- 逆 FFT ×4(+ 速度)→ Finalize → mip ----
			for (uint32_t i = 0; i < 4; ++i)
			{
				AddIfft2DPasses(graph, spectrum[i], scratch, nc);
			}
			if (wantsVelocity)
			{
				AddIfft2DPasses(graph, spectrumVel, scratch, nc);
				oceangen::gOceanFftCB velConstants{};
				velConstants.resolution = nc;
				velConstants.choppiness = _settings.choppiness;
				AddTexturePass(graph, _device, u8"OceanVelocityFinalize", _velocityFinalizePipeline,
					graph.CreateSRV(spectrumVel), graph.CreateUAV(velocity[c]), kComputeSteadyAccess, velConstants, groups, groups);
			}
			AddFinalizePasses(graph, spectrum[0], spectrum[1], spectrum[2], spectrum[3],
				_displacementHandle[c], _derivsHandle[c], nc, _settings.amplitude, _settings.choppiness);
			AddMipPasses(graph, _displacementHandle[c], nc);
			AddMipPasses(graph, _derivsHandle[c], nc);
		}
		_h0Dirty = false;

		// ---- foam: 移流付き時間蓄積(カスケード 0 の周期ドメイン)→ mip ----
		{
			oceangen::gOceanFoamCB foamConstants{};
			foamConstants.foamResolution = kFoamResolution;
			foamConstants.resetFlag = foamReset ? 1u : 0u;
			foamConstants.dt = dt;
			foamConstants.coverage = kFoamCoverageMeters;
			foamConstants.invCoverage = 1.0f / kFoamCoverageMeters;
			foamConstants.texel = texel;
			foamConstants.originX = _foamOriginX;
			foamConstants.originZ = _foamOriginZ;
			foamConstants.prevOriginX = prevOriginX;
			foamConstants.prevOriginZ = prevOriginZ;
			foamConstants.invPatch0 = 1.0f / CascadePatchLength(0);
			foamConstants.invPatch1 = 1.0f / CascadePatchLength(1);
			foamConstants.invPatch2 = 1.0f / CascadePatchLength(2);
			foamConstants.invPatch3 = 1.0f / CascadePatchLength(3);
			foamConstants.foamThreshold = _settings.foamThreshold;
			foamConstants.foamSoftness = _settings.foamSoftness;
			// 2026-09-06 調整(白い塊が浮く問題): 発生を波頭に限定(crestBias 0.4→0.1・高さ勾配は shader 側 ×2.5)、
			// source を細く(sharpen 4)、蓄積を速く減衰(半減期 ≈ 1.2 秒。密な芯は短命で、薄いレースは PS 側の
			// しきい値溶解で cov が小さくなっても残る)。平衡値 gain/(decay·ln2) ≈ 4.8(PS の瞬時値スケールと一致させる)。
			foamConstants.sharpen = kFoamSharpen;
			foamConstants.decayRate = 0.6f;
			foamConstants.gainRate = 1.2f; // 平衡 ≈ 2.9 × source: 波頭を一瞬通過した程度では cov 0.3〜0.6(レースのみ)
			foamConstants.crestBias = kFoamCrestBias;
			foamConstants.invHeightBound = 1.0f / (std::max)(_heightBoundWind, 0.05f); // 風波のみで波頭判定
			// source のカスケード別 mip: foam テクセル(1m)より細かいテクセルは box 平均で読む(点サンプルのエイリアス回避)。
			const float foamTexel{ texel };
			const auto sourceMip{ [&](const uint32_t c) {
				return (std::max)(std::log2(foamTexel * static_cast<float>(CascadeResolution(c)) / CascadePatchLength(c)), 0.0f);
			} };
			foamConstants.sourceMip0 = sourceMip(0);
			foamConstants.sourceMip1 = sourceMip(1);
			foamConstants.sourceMip2 = sourceMip(2);
			foamConstants.sourceMip3 = sourceMip(3);
			struct FoamPassData final
			{
				RGTextureSRV foamPrev{};
				RGTextureSRV velocity[kCascadeCount]{};
				RGTextureSRV disp[kCascadeCount]{};
				RGTextureSRV derivs[kCascadeCount]{};
				RGTextureUAV foamNext{};
			};
			const uint32_t foamGroups{ (kFoamResolution + 7) / 8 };
			(void)graph.AddComputePass<FoamPassData>(u8"OceanFoamSim",
				[&](ComputePassBuilder& builder, FoamPassData& data)
				{
					// 読みは全 mip 範囲 × 定常状態で宣言する(mip0 だけ別状態を経由させると、後続の
					// 全範囲・定常読みとの間で split barrier のペアが壊れる)。シェーダは mip0 を明示サンプル。
					data.foamPrev = builder.Read(graph.CreateSRV(foamPrev), kOutputSteadyAccess);
					for (uint32_t c = 0; c < kCascadeCount; ++c)
					{
						data.velocity[c] = builder.Read(graph.CreateSRV(velocity[c]), kComputeSteadyAccess);
					}
					for (uint32_t c = 0; c < kCascadeCount; ++c)
					{
						data.disp[c] = builder.Read(graph.CreateSRV(_displacementHandle[c]), kOutputSteadyAccess);
						data.derivs[c] = builder.Read(graph.CreateSRV(_derivsHandle[c]), kOutputSteadyAccess);
					}
					data.foamNext = builder.Write(graph.CreateUAV(foamNext, RGTextureSubresourceRange::Mip(0)));
				},
				[device = &_device, pipeline = _foamSimPipeline, foamConstants, foamGroups](
					const RenderGraphRegistry& registry, const FoamPassData& data, rhi::CommandContext& commandContext) mutable
				{
					foamConstants.foamPrevSrv = registry.GetSrvIndex(data.foamPrev);
					foamConstants.velocitySrv0 = registry.GetSrvIndex(data.velocity[0]);
					foamConstants.velocitySrv1 = registry.GetSrvIndex(data.velocity[1]);
					foamConstants.velocitySrv2 = registry.GetSrvIndex(data.velocity[2]);
					foamConstants.velocitySrv3 = registry.GetSrvIndex(data.velocity[3]);
					foamConstants.dispSrv3 = registry.GetSrvIndex(data.disp[3]);
					foamConstants.derivsSrv3 = registry.GetSrvIndex(data.derivs[3]);
					foamConstants.dispSrv0 = registry.GetSrvIndex(data.disp[0]);
					foamConstants.dispSrv1 = registry.GetSrvIndex(data.disp[1]);
					foamConstants.dispSrv2 = registry.GetSrvIndex(data.disp[2]);
					foamConstants.derivsSrv0 = registry.GetSrvIndex(data.derivs[0]);
					foamConstants.derivsSrv1 = registry.GetSrvIndex(data.derivs[1]);
					foamConstants.derivsSrv2 = registry.GetSrvIndex(data.derivs[2]);
					foamConstants.foamUav = registry.GetUavIndex(data.foamNext);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, foamConstants);
					commandContext.Dispatch(foamGroups, foamGroups, 1);
				});

			// foam mip(R16F の 2×2 平均 = coverage 保存の縮小)。
			for (uint32_t mip = 1; mip < MipCountForResolution(kFoamResolution); ++mip)
			{
				const uint32_t size{ (std::max)(kFoamResolution >> mip, 1u) };
				oceangen::gOceanFoamCB mipConstants{};
				mipConstants.mipSize = size;
				struct FoamMipPassData final
				{
					RGTextureSRV src{};
					RGTextureUAV dst{};
				};
				(void)graph.AddComputePass<FoamMipPassData>(u8"OceanFoamMip",
					[&](ComputePassBuilder& builder, FoamMipPassData& data)
					{
						data.src = builder.Read(graph.CreateSRV(foamNext, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip - 1))), kComputeSteadyAccess);
						data.dst = builder.Write(graph.CreateUAV(foamNext, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
					},
					[device = &_device, pipeline = _foamMipPipeline, mipConstants, size](
						const RenderGraphRegistry& registry, const FoamMipPassData& data, rhi::CommandContext& commandContext) mutable
					{
						mipConstants.mipSrv = registry.GetSrvIndex(data.src);
						mipConstants.mipUav = registry.GetUavIndex(data.dst);
						commandContext.SetPipeline(pipeline);
						UploadPassConstants(*device, commandContext, mipConstants);
						commandContext.Dispatch((size + 7) / 8, (size + 7) / 8, 1);
					});
			}
			_foamHandle = foamNext;
			_foamIndex = foamNextIndex;
		}
	}
}
