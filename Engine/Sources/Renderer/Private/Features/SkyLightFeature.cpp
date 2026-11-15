#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/LightUnits.h> // kHdriToSceneRadiance(HDRI 相対値 → シーンカラー空間)
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
// パス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/EnvBrdfLut.CsEnvBrdfLut.g.h>
// 3 エントリは共有の gSkyCapture(b2)を使う=生成ミラーは gSkyCaptureCB(どのエントリの .g.h でも同一)。
#include <Passes/SkyLightCapture.CsSkyIrradianceSh.g.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSkyLight, Info, All);
		// 切り分け用(MeshletCookQuality.md §89 の撮影の 2 状態): 次に描くフレームの放射照度 SH9(float4 × 9)を読み戻し、
		// MaxFramesInFlight 後にログへ書く(10 進と 16 進のビット)。1 回だけの操作なので CVar ではなくコマンド
		// (描画側が CVar を書き戻さない。要求はコマンド → 描画が 1 回だけ引き取る)。
		std::atomic<bool> g_dumpSkyLightShRequested{ false };
		ConsoleCommand g_cmdDumpSkyLightSh{
			u8"r.Debug.DumpSkyLightSh",
			u8"切り分け用: 次に描くフレームのスカイライトの SH9 を読み戻してログへ書く(1 回だけ)",
			[](Span<const StringView>)
			{
				g_dumpSkyLightShRequested.store(true, std::memory_order::relaxed);
			}
		};
	}

	SkyLightFeature::SkyLightFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* package, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(package, entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_envBrdfPipeline = makeComputePipeline("Passes.EnvBrdfLut", "CsEnvBrdfLut", u8"EnvBrdfLutPipeline");
		_irradianceShPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsSkyIrradianceSh", u8"SkyLightIrradianceShPipeline");
	_skyViewToCubePipeline = makeComputePipeline("Passes.SkyLightCapture", "CsSkyViewToCube", u8"SkyLightSkyViewToCubePipeline");
		_prefilterPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsPrefilterEnvMap", u8"SkyLightPrefilterPipeline");
		_cubeTransformCopyPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsCubeTransformCopy", u8"SkyLightCubeTransformCopyPipeline");

		// 環境 BRDF LUT(永続。初回フレームに一度だけ焼き、以後は bindless SRV で読むだけ)。
		rhi::TextureCreateDesc lutDesc{};
		lutDesc.width = kEnvBrdfLutWidth;
		lutDesc.height = kEnvBrdfLutHeight;
		lutDesc.format = rhi::TextureFormat::R16G16_Float;
		lutDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		lutDesc.debugName = u8"Passes.EnvBrdfLut";
		_envBrdfLut = device.CreateTexture(lutDesc);

		// 環境キューブマップ(equirect からの変換先。SH/プリフィルタのソース)。
		rhi::TextureCreateDesc cubeDesc{};
		cubeDesc.width = kEnvCubemapSize;
		cubeDesc.height = kEnvCubemapSize;
		cubeDesc.depthOrArraySize = 6;
		cubeDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		cubeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		cubeDesc.debugName = u8"SkyLightSourceCubemap";
		_sourceCubemap = device.CreateTexture(cubeDesc);

		// TextureCube ビュー(既定 SRV は 2DArray)。永続テクスチャなのでビュー index は安定=一度取得して保持。
		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		_sourceCubemapSrv = device.GetSrvIndex(_sourceCubemap, cubeView);

		// GGX プリフィルタ済みキューブマップ(ミップ = roughness)。
		cubeDesc.numMipLevels = static_cast<uint8_t>(kPrefilteredMipCount);
		cubeDesc.debugName = u8"SkyLightPrefilteredCubemap";
		_prefilteredCubemap = device.CreateTexture(cubeDesc);
		_prefilteredCubemapSrv = device.GetSrvIndex(_prefilteredCubemap, cubeView);

		// 放射照度 SH9(float4 × 9 = 144B。raw UAV 書き・raw SRV 読み)。
		rhi::BufferDesc shDesc{};
		shDesc.sizeInBytes = 9 * 16;
		shDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		shDesc.memory = rhi::MemoryAccess::GpuOnly;
		shDesc.debugName = u8"SkyLightIrradianceSh";
		_irradianceSh = device.CreateBuffer(shDesc);
	}

	SkyLightFeature::~SkyLightFeature()
	{
		if (_irradianceSh.IsValid()) { _device.DestroyBuffer(_irradianceSh); }
		if (_debugShReadback.IsValid()) { _device.DestroyBuffer(_debugShReadback); }
		if (_prefilteredCubemap.IsValid()) { _device.DestroyTexture(_prefilteredCubemap); }
		if (_sourceCubemap.IsValid()) { _device.DestroyTexture(_sourceCubemap); }
		if (_envBrdfLut.IsValid()) { _device.DestroyTexture(_envBrdfLut); }
	}

	void SkyLightFeature::AddDebugShDump(RenderGraph& graph, const uint64_t frameIndex)
	{
		constexpr uint64_t kShBytes{ 9 * 16 };
		if (_debugShCopiedFrame != 0 && frameIndex >= _debugShCopiedFrame + rhi::MaxFramesInFlight)
		{
			float values[36]{};
			std::memcpy(values, _device.GetMappedAddress(_debugShReadback), sizeof(values));
			for (uint32_t i{ 0 }; i < 9; ++i)
			{
				uint32_t bits[4]{};
				std::memcpy(bits, values + i * 4, sizeof(bits));
				ZEN_LOG(LogSkyLight, Info, u8"[SkyLightSh] frame {Frame} sh[{I}] = {X:.9g} {Y:.9g} {Z:.9g} {W:.9g} bits {BX:08x} {BY:08x} {BZ:08x} {BW:08x}",
					_debugShCopiedFrame, i, values[i * 4], values[i * 4 + 1], values[i * 4 + 2], values[i * 4 + 3], bits[0], bits[1], bits[2], bits[3]);
			}
			_debugShCopiedFrame = 0;
		}
		// 読み戻せる状態になってから要求を引き取る(揃うまでは要求を残す)。
		if (_debugShCopiedFrame != 0 || !_irradianceSh.IsValid() || !_captured
			|| !g_dumpSkyLightShRequested.exchange(false, std::memory_order::relaxed))
		{
			return;
		}
		if (!_debugShReadback.IsValid())
		{
			_debugShReadback = _device.CreateBuffer({ .sizeInBytes = kShBytes, .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"SkyLightShDebugReadback" });
		}
		const RGBufferHandle sh{ graph.ImportBuffer(u8"SkyLightIrradianceShDebug", _irradianceSh, _device.GetBufferDesc(_irradianceSh),
			rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle readback{ graph.ImportBuffer(u8"SkyLightShDebugReadback", _debugShReadback, _device.GetBufferDesc(_debugShReadback),
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData { RGBufferReadAccess sh{}; };
		graph.AddComputePass<CopyData>(u8"SkyLightShDebugCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.sh = builder.Read(sh, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readback, rhi::PipelineAccess::CopyDst);
				builder.SideEffect();
			},
			[target = _debugShReadback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(target, 0, registry.GetBuffer(data.sh), 0, kShBytes);
			});
		_debugShCopiedFrame = frameIndex;
	}

	void SkyLightFeature::AddPasses(RenderGraph& graph, const uint64_t frameIndex)
	{
		// キャプチャ翌フレームからサンプル可能(終端 SRV 遷移がグラフ末尾のため。ヘッダ参照)。
		_readyForSampling = _captured;
		AddDebugShDump(graph, frameIndex);

		if (_envBrdfBaked)
		{
			return; // 焼き込み済み(LUT はビュー/シーン非依存。SrvPixel 状態で安定)
		}
		_envBrdfBaked = true;
		_envBrdfBakedFrame = frameIndex;

		// 永続テクスチャを import して 1 回だけ焼く。終了状態を SrvPixel にしておけば、
		// 以後の消費(ライティング PS)は import もバリアも不要で bindless 読みできる。
		const RGTextureHandle lut{ graph.ImportTexture(u8"Passes.EnvBrdfLut", _envBrdfLut,
			_device.GetTextureDesc(_envBrdfLut), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		struct EnvBrdfPassData
		{
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<EnvBrdfPassData>(
			u8"Passes.EnvBrdfLut",
			[&](ComputePassBuilder& builder, EnvBrdfPassData& passData)
			{
				passData.output = builder.Write(graph.CreateUAV(lut));
				builder.SideEffect(); // 出力はグラフ内で消費されない(永続 LUT)= カリングさせない
			},
			[device = &_device, pipeline = _envBrdfPipeline](
				const RenderGraphRegistry& registry, const EnvBrdfPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gEnvBrdfConstantsCB constants{};
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.lutWidth = kEnvBrdfLutWidth;
				constants.lutHeight = kEnvBrdfLutHeight;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(kEnvBrdfLutWidth + 7) / 8,
					(kEnvBrdfLutHeight + 7) / 8, 1);
			});
	}

	void SkyLightFeature::SetCubeSource(const uint32_t cubeSrv) noexcept
	{
		_externalCubeSrv = cubeSrv;
		_cubeCapturePending = cubeSrv != rhi::InvalidBindlessIndex;
	}

	void SkyLightFeature::SetCubeSourceTransform(const float yawRadians, const float intensity) noexcept
	{
		const float clampedIntensity{ intensity < 0.0f ? 0.0f : intensity };
		if (yawRadians == _cubeSourceYaw && clampedIntensity == _cubeSourceIntensity)
		{
			return;
		}
		_cubeSourceYaw = yawRadians;
		_cubeSourceIntensity = clampedIntensity;
		if (HasCubeSource())
		{
			_cubeCapturePending = true; // 次フレームの UpdateEnvironmentCapture で焼き直す
		}
	}

	float SkyLightFeature::CubeSourceRadianceScale() const noexcept
	{
		return _cubeSourceIntensity * kHdriToSceneRadiance;
	}

	void SkyLightFeature::SetProceduralScale(const float r, const float g, const float b, const bool lowerHemisphereBlack) noexcept
	{
		_proceduralScale = { r, g, b };
		_proceduralLowerHemisphereBlack = lowerHemisphereBlack;
	}

	bool SkyLightFeature::HasCubeSource() const noexcept
	{
		return _externalCubeSrv != rhi::InvalidBindlessIndex;
	}

	void SkyLightFeature::UpdateEnvironmentCapture(RenderGraph& graph)
	{
		// pending はソース変更時のみ立つ=通常フレームは no-op。
		if (_cubeCapturePending)
		{
			_cubeCapturePending = false;
			CaptureFromCube(graph, _externalCubeSrv);
		}
	}

	// 外部キューブから SH9+プリフィルタを焼く(CaptureFromEquirect の尾部と同型。equirect→cube 変換なし)。
	void SkyLightFeature::CaptureFromCube(RenderGraph& graph, const uint32_t cubeSrv)
	{
		_captured = true;
		_proceduralCaptureKeyValid = false; // 中身が手続きスカイでなくなった

		const RGTextureHandle prefiltered{ graph.ImportTexture(u8"SkyLightPrefilteredCubemap", _prefilteredCubemap,
			_device.GetTextureDesc(_prefilteredCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle shBuffer{ graph.ImportBuffer(u8"SkyLightIrradianceSh", _irradianceSh,
			_device.GetBufferDesc(_irradianceSh), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- 0) 外部キューブ → ソースキューブ(yaw/intensity 焼き込み)。生の放射輝度を直接引く消費者
		//      (ReflectionProbe の空補完 / gi.bakevolume / パストレーサ)が背景・IBL と一致するように。 ----
		const RGTextureHandle sourceCube{ graph.ImportTexture(u8"SkyLightSourceCubemap", _sourceCubemap,
			_device.GetTextureDesc(_sourceCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute) };
		{
			struct TransformCopyPassData
			{
				RGTextureUAV outputCube{};
			};
			(void)graph.AddComputePass<TransformCopyPassData>(
				u8"SkyLightCubeTransformCopy",
				[&](ComputePassBuilder& builder, TransformCopyPassData& passData)
				{
					passData.outputCube = builder.Write(graph.CreateUAV(sourceCube));
					builder.SideEffect(); // 永続テクスチャ(消費はグラフ外の bindless 読み)
				},
				[device = &_device, pipeline = _cubeTransformCopyPipeline, cubeSrv,
					yaw = _cubeSourceYaw, scale = CubeSourceRadianceScale()](
					const RenderGraphRegistry& registry, const TransformCopyPassData& passData, rhi::CommandContext& commandContext)
				{
					generated::targets::windows_dx12::gSkyCaptureCB constants{};
					constants.sourceCubeSrvIndex = cubeSrv;
					constants.sourceYaw = yaw;
					constants.sourceScale = scale;
					constants.outputUavIndex = registry.GetUavIndex(passData.outputCube);
					constants.faceSize = kEnvCubemapSize;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((kEnvCubemapSize + 7) / 8, (kEnvCubemapSize + 7) / 8, 6);
				});
		}

		struct IrradiancePassData
		{
			RGBufferWriteAccess outputSh{};
		};
		(void)graph.AddComputePass<IrradiancePassData>(
			u8"SkyLightIrradianceSh",
			[&](ComputePassBuilder& builder, IrradiancePassData& passData)
			{
				// 入力キューブは graph 管理外の永続テクスチャ(SRV 状態で安定)なのでバリア不要。
				passData.outputSh = builder.Write(shBuffer, rhi::PipelineAccess::UavCompute);
				builder.SideEffect();
			},
			[device = &_device, pipeline = _irradianceShPipeline, cubeSrv,
				yaw = _cubeSourceYaw, scale = CubeSourceRadianceScale()](
				const RenderGraphRegistry& registry, const IrradiancePassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gSkyCaptureCB constants{};
				constants.sourceCubeSrvIndex = cubeSrv;
				constants.sourceYaw = yaw;
				constants.sourceScale = scale;
				constants.outputUavIndex = registry.GetUavIndex(passData.outputSh);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});

		struct PrefilterPassData
		{
			RGTextureUAV outputCube{};
		};
		for (uint32_t mip{ 0 }; mip < kPrefilteredMipCount; ++mip)
		{
			(void)graph.AddComputePass<PrefilterPassData>(
				u8"SkyLightPrefilterEnvMap",
				[&](ComputePassBuilder& builder, PrefilterPassData& passData)
				{
					passData.outputCube = builder.Write(graph.CreateUAV(prefiltered,
						RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
					builder.SideEffect();
				},
				[device = &_device, pipeline = _prefilterPipeline, mip, cubeSrv,
					yaw = _cubeSourceYaw, scale = CubeSourceRadianceScale()](
					const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
				{
					const uint32_t mipSize{ kEnvCubemapSize >> mip };
					generated::targets::windows_dx12::gSkyCaptureCB prefilterConstants{};
					prefilterConstants.sourceCubeSrvIndex = cubeSrv;
					prefilterConstants.sourceYaw = yaw;
					prefilterConstants.sourceScale = scale;
					prefilterConstants.outputUavIndex = registry.GetUavIndex(passData.outputCube);
					prefilterConstants.mipSize = mipSize;
					prefilterConstants.roughness = static_cast<float>(mip) / static_cast<float>(kPrefilteredMipCount - 1);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, prefilterConstants);
					commandContext.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 6);
				});
		}
		PublishForBindlessReads(graph, sourceCube, prefiltered, shBuffer);
	}

	void SkyLightFeature::PublishForBindlessReads(RenderGraph& graph, const RGTextureHandle sourceCube,
		const RGTextureHandle prefiltered, const RGBufferHandle shBuffer)
	{
		// 焼いた結果はライティング・水面・キャプチャ等が**グラフに宣言せず** bindless SRV で読む(同じグラフの後続パスも)。
		// import の終端状態への復帰はグラフ末尾(エピローグ)なので、そのままだと後続パスが UNORDERED_ACCESS レイアウトの
		// まま読む(GPU-based validation の ERROR)。焼いた直後に「読むだけ」のパスを置き、ここで SRV へ遷移させる
		// (同じグラフィックスキューの後続パスはこの遷移より後に実行される)。
		struct PublishPassData
		{
			RGTextureSRV sourceCube{};
			RGTextureSRV prefiltered{};
			RGBufferReadAccess sh{};
		};
		constexpr rhi::PipelineAccess kExternalRead{ rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute };
		(void)graph.AddComputePass<PublishPassData>(
			u8"SkyLightPublish",
			[&](ComputePassBuilder& builder, PublishPassData& passData)
			{
				passData.sourceCube = builder.Read(graph.CreateSRV(sourceCube), kExternalRead);
				passData.prefiltered = builder.Read(graph.CreateSRV(prefiltered), kExternalRead);
				passData.sh = builder.Read(shBuffer, kExternalRead);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const PublishPassData&, rhi::CommandContext&) {});
	}

	void SkyLightFeature::CaptureFromSkyView(RenderGraph& graph, RGTextureHandle skyViewLut,
		Span<const std::byte> atmosphereConstants)
	{
		generated::targets::windows_dx12::gSkyCaptureCB constants{};
		if (atmosphereConstants.size() != sizeof(constants.atmosphere))
		{
			return; // レイアウト不一致(生成ミラーの版ずれ)。安全側の no-op
		}
		std::memcpy(&constants.atmosphere, atmosphereConstants.data(), sizeof(constants.atmosphere));

		// 空が変わっていなければ焼き直さない。キューブの中身に効くのは大気の媒質・太陽(方向・照度)・カメラの高度だけ
		// (SkyView LUT は地表の真上と太陽の方向を基準に引くので、視線の向き・水平位置・画面解像度には依らない)。
		// 高度は焼いたときから 10 m 以上動いたら焼き直す(刻みに丸めると境界をまたぐ数 m の上下で焼き直してしまう)。
		static_assert(sizeof(constants.atmosphere) == kAtmosphereConstantsSize, "SkyAtmosphereConstants のサイズが変わった");
		auto key{ constants.atmosphere };
		key.skyInvViewProjCol0 = {};
		key.skyInvViewProjCol1 = {};
		key.skyInvViewProjCol2 = {};
		key.skyInvViewProjCol3 = {};
		key.screenResolution = {};
		key.pad0 = 0.0f;
		key.pad1 = 0.0f;
		key.pad2 = {};
		const float altitudeKm{ key.cameraPosKm.Length() - key.bottomRadiusKm };
		key.cameraPosKm = {};
		std::array<std::byte, kAtmosphereConstantsSize> keyBytes{};
		std::memcpy(keyBytes.data(), &key, sizeof(key));
		// 1 フレームに判定するのは最初のビューだけ(SkyLight はシーンに 1 つ = ビューごとの結果は持てない)。高度の違うビューが
		// 同じフレームに並んでも、ビューの数だけ焼き直して最後のビューの高度で上書きし合わない。
		const uint64_t frame{ _device.FrameCount() };
		if (_captured && _proceduralCaptureFrame == frame)
		{
			return;
		}
		_proceduralCaptureFrame = frame;
		constexpr float kRecaptureAltitudeKm{ 0.01f };
		if (_captured && _proceduralCaptureKeyValid && keyBytes == _proceduralCaptureKey
			&& std::abs(altitudeKm - _proceduralCaptureAltitudeKm) < kRecaptureAltitudeKm
			&& _proceduralScale == _proceduralCaptureScale && _proceduralLowerHemisphereBlack == _proceduralCaptureLowerHemisphereBlack)
		{
			return;
		}
		_proceduralCaptureKey = keyBytes;
		_proceduralCaptureAltitudeKm = altitudeKm;
		_proceduralCaptureScale = _proceduralScale;
		_proceduralCaptureLowerHemisphereBlack = _proceduralLowerHemisphereBlack;
		_proceduralCaptureKeyValid = true;
		_captured = true;
		// 環境光の強さ(SkyLightComponent)。SkyView → キューブの展開で掛ける(後段の SH9 / プリフィルタは等倍)。
		constants.proceduralScale = Vector3f{ _proceduralScale[0], _proceduralScale[1], _proceduralScale[2] };
		constants.proceduralLowerHemisphereBlack = _proceduralLowerHemisphereBlack ? 1u : 0u;

		const RGTextureHandle sourceCube{ graph.ImportTexture(u8"SkyLightSourceCubemap", _sourceCubemap,
			_device.GetTextureDesc(_sourceCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute) };
		const RGTextureHandle prefiltered{ graph.ImportTexture(u8"SkyLightPrefilteredCubemap", _prefilteredCubemap,
			_device.GetTextureDesc(_prefilteredCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle shBuffer{ graph.ImportBuffer(u8"SkyLightIrradianceSh", _irradianceSh,
			_device.GetBufferDesc(_irradianceSh), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- 1) SkyView LUT → 環境キューブマップ(Procedural)。 ----
		struct SkyViewPassData
		{
			RGTextureSRV skyViewLut{};
			RGTextureUAV outputCube{};
		};
		(void)graph.AddComputePass<SkyViewPassData>(
			u8"SkyLightSkyViewToCube",
			[&](ComputePassBuilder& builder, SkyViewPassData& passData)
			{
				passData.skyViewLut = builder.Read(graph.CreateSRV(skyViewLut));
				passData.outputCube = builder.Write(graph.CreateUAV(sourceCube));
			},
			[device = &_device, pipeline = _skyViewToCubePipeline, constants](
				const RenderGraphRegistry& registry, const SkyViewPassData& passData, rhi::CommandContext& commandContext) mutable
			{
				constants.skyViewLutIndex = registry.GetSrvIndex(passData.skyViewLut);
				constants.outputUavIndex = registry.GetUavIndex(passData.outputCube);
				constants.faceSize = kEnvCubemapSize;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((kEnvCubemapSize + 7) / 8, (kEnvCubemapSize + 7) / 8, 6);
			});

		// ---- 2) SH9 / 3) プリフィルタ(CaptureFromEquirect と同型の尾部。共通化は将来の整理)。 ----
		struct IrradiancePassData
		{
			RGTextureSRV sourceCube{};
			RGBufferWriteAccess outputSh{};
		};
		(void)graph.AddComputePass<IrradiancePassData>(
			u8"SkyLightIrradianceSh",
			[&](ComputePassBuilder& builder, IrradiancePassData& passData)
			{
				passData.sourceCube = builder.Read(graph.CreateSRV(sourceCube));
				passData.outputSh = builder.Write(shBuffer, rhi::PipelineAccess::UavCompute);
				builder.SideEffect();
			},
			[device = &_device, pipeline = _irradianceShPipeline, sourceCubeSrv = _sourceCubemapSrv](
				const RenderGraphRegistry& registry, const IrradiancePassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gSkyCaptureCB shConstants{};
				shConstants.sourceCubeSrvIndex = sourceCubeSrv;
				shConstants.sourceScale = 1.0f; // Procedural: 回転なし・等倍(0 のままだと真っ黒)
				shConstants.outputUavIndex = registry.GetUavIndex(passData.outputSh);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, shConstants);
				commandContext.Dispatch(1, 1, 1);
			});

		struct PrefilterPassData
		{
			RGTextureSRV sourceCube{};
			RGTextureUAV outputCube{};
		};
		// mip ごとに独立した UAV ビューへ書く(サブリソース追跡により mip 間の偽の直列依存が無い)。
		for (uint32_t mip{ 0 }; mip < kPrefilteredMipCount; ++mip)
		{
			(void)graph.AddComputePass<PrefilterPassData>(
				u8"SkyLightPrefilterEnvMap",
				[&](ComputePassBuilder& builder, PrefilterPassData& passData)
				{
					passData.sourceCube = builder.Read(graph.CreateSRV(sourceCube));
					passData.outputCube = builder.Write(graph.CreateUAV(prefiltered,
						RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
					builder.SideEffect();
				},
				[device = &_device, pipeline = _prefilterPipeline, mip, sourceCubeSrv = _sourceCubemapSrv](
					const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
				{
					const uint32_t mipSize{ kEnvCubemapSize >> mip };
					generated::targets::windows_dx12::gSkyCaptureCB prefilterConstants{};
					prefilterConstants.sourceCubeSrvIndex = sourceCubeSrv;
					prefilterConstants.sourceScale = 1.0f; // Procedural: 回転なし・等倍
					prefilterConstants.outputUavIndex = registry.GetUavIndex(passData.outputCube);
					prefilterConstants.mipSize = mipSize;
					prefilterConstants.roughness = static_cast<float>(mip) / static_cast<float>(kPrefilteredMipCount - 1);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, prefilterConstants);
					commandContext.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 6);
				});
		}
		PublishForBindlessReads(graph, sourceCube, prefiltered, shBuffer);
	}

	uint32_t SkyLightFeature::EnvBrdfLutSrv() const
	{
		return _envBrdfLut.IsValid() ? _device.GetSrvIndex(_envBrdfLut) : rhi::InvalidBindlessIndex;
	}

	uint32_t SkyLightFeature::IrradianceShSrv() const
	{
		return _irradianceSh.IsValid() ? _device.GetSrvIndex(_irradianceSh) : rhi::InvalidBindlessIndex;
	}

	uint32_t SkyLightFeature::PrefilteredCubemapSrv() const
	{
		return _prefilteredCubemapSrv;
	}
}
