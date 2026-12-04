#include "CircularOccluderAoPass.h"
#include "SsaoOccluderRayTable.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnShaders/PostProcess/SsaoCircularOccluder.CsOccluderAoPrepass.g.h> // 生成ミラー(gOccluderAoCB)。レイアウトは static_assert 済み。
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace zen
{
	namespace
	{
		// 調整値(手法の選択 r.SSAO.Method と品質 r.SSAO.Quality は RenderPipeline 側 = どのパス群を積むかのゲート)。
		// ここに無い値(MIP バイアス −4・傾きの補正の上限 4・裏面のしきい値 0.5・フィルタの感度 512 / 128)は元実装の既定値で固定。
		static CVarFloat GCVarOccluderAoRadius(u8"r.SSAO.Occluder.Radius", 1.0f,
			u8"円形遮蔽物 AO(r.SSAO.Method 1)が遮蔽を探す最大半径(ワールドの長さ)。大きくすると画面上の半径の上限(MaxScreenRadius)が効く");
		static CVarFloat GCVarOccluderAoMaxScreenRadius(u8"r.SSAO.Occluder.MaxScreenRadius", 0.2f,
			u8"円形遮蔽物 AO の画面上の半径の上限(画面の高さに対する比。推奨 0.1〜0.25。0.5 を超えると標本の多くが画面の外へ出る)");
		static CVarFloat GCVarOccluderAoBackfaceBoost(u8"r.SSAO.Occluder.BackfaceBoost", 0.0f,
			u8"円形遮蔽物 AO: 裏面の遮蔽物を広げて薄い面の光漏れを抑える度合い(0 = 平均として最も正確・既定 〜 1 = コントラスト最大。階段状の形で暗くなりすぎる)");
		static CVarInt GCVarOccluderAoFilter(u8"r.SSAO.Occluder.Filter", 2,
			u8"円形遮蔽物 AO の空間フィルタ(テンポラル蓄積の前処理): 0=なし 1=5 タップ 2=13 タップ(既定)");

		constexpr float kMipBias{ -4.0f };
		constexpr float kMaxSlopeCompensation{ 4.0f };
		constexpr float kBackfaceThreshold{ 0.5f };
		constexpr float kFilterDepthSensitivity{ 512.0f };
		constexpr float kFilterNormalSensitivity{ 128.0f };
		constexpr uint32_t kMaxPackedMipLevels{ 8 }; // シェーダの出力スロット数(output0..7)

		// SsaoCircularOccluder.slang の OccluderAoPassConstants(b2)の生成ミラー。
		using OccluderAoPassConstants = zen::generated::targets::windows_dx12::gOccluderAoCB;

		/** 時間位相 → 32 bit の乱数の種(シェーダは上位 / 下位 16 bit とビットごとのシフトを別々に使うので、全ビットを散らす)。 */
		[[nodiscard]] uint32_t SeedFromNoiseIndex(const uint32_t noiseIndex) noexcept
		{
			uint32_t x{ noiseIndex * 747796405u + 2891336453u };
			x ^= x >> 16;
			x *= 0x7FEB352Du;
			x ^= x >> 15;
			x *= 0x846CA68Bu;
			x ^= x >> 16;
			return x;
		}

		// @thirdparty Begin - CORTAO
		// CORTAO Reference Implementation v1.0.3 の src/CORTAOParameters.h(populatePrepassParameters / populateMainPassParameters /
		// populateFilterPassParameters の透視投影・flipY の経路)を Zen の行列へ合わせて移植したもの。
		// 元: Copyright (c) 2026 Daniel Isheden. MIT License(全文は Engine/Shaders/Private/ZnShaders/PostProcess/SsaoCircularOccluder.slang の
		// @thirdparty ブロック、同フォルダの CORTAO.tps)。
		//
		// 行列の対応: 元実装が求める射影は右手系・-Z 前方の [a 0 b 0; 0 c d 0; 0 0 e f; 0 0 -1 0] で、Zen の ViewToClip
		// (列優先の列ベクトル行列)と同じ形。a = 列 0 の x、c = 列 1 の y、中心のずれ b, d = 列 2 の x, y(TAA のジッタはここに入る)。
		// 逆行列の対応する要素は 1/a・1/c・b/a・d/c。テクスチャ座標は上が 0(NDC の +1)なので元実装の flipY = true の式を使う。
		void FillConstants(OccluderAoPassConstants& consts, const uint32_t width, const uint32_t height, const uint32_t mipCount,
			const uint32_t randomSeed, const Matrix44f& worldToView, const Matrix44f& viewToClip)
		{
			const auto rotationColumn = [&worldToView](const int32_t i) noexcept
			{
				const Vector4f c{ worldToView.GetColumn(i) };
				return Vector4f{ c.GetX(), c.GetY(), c.GetZ(), 0.0f };
			};
			consts.viewRotCol0 = rotationColumn(0);
			consts.viewRotCol1 = rotationColumn(1);
			consts.viewRotCol2 = rotationColumn(2);

			const float projX{ ProjectionScaleX(viewToClip) };
			const float projY{ ProjectionScaleY(viewToClip) };
			const float projOffsetX{ viewToClip.GetColumn(2).GetX() };
			const float projOffsetY{ viewToClip.GetColumn(2).GetY() };
			const float invX{ 1.0f / projX };
			const float invY{ 1.0f / projY };
			const float invOffsetX{ projOffsetX * invX };
			const float invOffsetY{ projOffsetY * invY };

			consts.packedResolution = width | (height << 16u);
			consts.randomSeed = randomSeed;
			consts.mipCount = mipCount;

			// 深度の線形化: viewZ = mul / (add − depth)(SSAOPass::UpdateGtaoConstants と同じ規約。無限遠 reverse-Z は mul = −near, add = 0)。
			// シェーダは 1 / viewZ = depth * depthScale + depthOffset で使う。reverse-Z では depthScale > 0 = 空の深度は 0 と判定される。
			const float depthLinearizeMul{ -viewToClip.GetColumn(3).GetZ() };
			float depthLinearizeAdd{ viewToClip.GetColumn(2).GetZ() };
			if (depthLinearizeMul * depthLinearizeAdd < 0.0f)
			{
				depthLinearizeAdd = -depthLinearizeAdd;
			}
			consts.depthScale = -1.0f / depthLinearizeMul;
			consts.depthOffset = depthLinearizeAdd / depthLinearizeMul;

			consts.normalBias = invX / static_cast<float>(width) * std::sqrt(2.0f);
			consts.radius = (std::max)(GCVarOccluderAoRadius.Get(), 1.0e-4f);

			consts.unprojectParams = Vector4f{ 2.0f * invX, -2.0f * invY, -invX + invOffsetX, invY + invOffsetY };
			consts.projectionParams = Vector4f{ 0.5f * projX, -0.5f * projY, -0.5f + 0.5f * projOffsetX, -0.5f - 0.5f * projOffsetY };

			const float screenRadiusRatio{ (std::max)(GCVarOccluderAoMaxScreenRadius.Get(), 1.0e-3f) };
			const float maxApparentCircleRadius{ invY * screenRadiusRatio * 2.0f };
			consts.maxApparentCircleRadiusCoefficient = maxApparentCircleRadius / std::sqrt(maxApparentCircleRadius * maxApparentCircleRadius + 1.0f);
			consts.mipBias = std::log2(projY * static_cast<float>(height) * 0.5f) + kMipBias;
			consts.inverseMaxSlopeCompensation = 1.0f / kMaxSlopeCompensation;
			consts.backfaceThreshold = kBackfaceThreshold;
			consts.backfaceBoost = std::clamp(GCVarOccluderAoBackfaceBoost.Get(), 0.0f, 1.0f);

			consts.filterDepthSensitivity = kFilterDepthSensitivity;
			consts.filterNormalSensitivity = kFilterNormalSensitivity;
		}
		// @thirdparty End - CORTAO
	}

	CircularOccluderAoPass::CircularOccluderAoPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// 遮蔽 LUT(CPU の定数・16 bit)を 1 要素 32 bit へ広げてステージングへ置く(シェーダは ByteAddressBuffer を 4 バイト単位で読む)。
		// GPU 側へは初回の AddPasses で写す。
		{
			const Span<const uint16_t> table{ SsaoOccluderRayTable() };
			const uint64_t sizeInBytes{ table.size() * sizeof(uint32_t) };
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeInBytes;
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"SsaoOccluderRayTable";
			_rayTable = _device.CreateBuffer(desc);
			rhi::BufferDesc stagingDesc{};
			stagingDesc.sizeInBytes = sizeInBytes;
			stagingDesc.usage = rhi::BufferUsage::CopySrc;
			stagingDesc.memory = rhi::MemoryAccess::Upload;
			stagingDesc.debugName = u8"SsaoOccluderRayTableStaging";
			_rayTableStaging = _device.CreateBuffer(stagingDesc);
			uint32_t* const dst{ static_cast<uint32_t*>(_device.GetMappedAddress(_rayTableStaging)) };
			for (size_t i{ 0 }; i < table.size(); ++i)
			{
				dst[i] = table[i];
			}
		}

		// エントリはすべて ZnShaders/PostProcess/SsaoCircularOccluder.slang。PSO はここで一度だけ作る(手法を切り替えた瞬間に作らない)。
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.SsaoCircularOccluder", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_prepassPipeline = makeComputePipeline("CsOccluderAoPrepass", u8"OccluderAoPrepassPipeline");
		_mainPipelines[0] = makeComputePipeline("CsOccluderAoMainLow", u8"OccluderAoMainLowPipeline");
		_mainPipelines[1] = makeComputePipeline("CsOccluderAoMainMedium", u8"OccluderAoMainMediumPipeline");
		_mainPipelines[2] = makeComputePipeline("CsOccluderAoMainHigh", u8"OccluderAoMainHighPipeline");
		_mainPipelines[3] = makeComputePipeline("CsOccluderAoMainUltra", u8"OccluderAoMainUltraPipeline");
		_filterPipelines[0] = makeComputePipeline("CsOccluderAoFilterSmall", u8"OccluderAoFilterSmallPipeline");
		_filterPipelines[1] = makeComputePipeline("CsOccluderAoFilterLarge", u8"OccluderAoFilterLargePipeline");
	}

	CircularOccluderAoPass::~CircularOccluderAoPass()
	{
		if (_rayTable.IsValid()) { _device.DestroyBuffer(_rayTable); }
		if (_rayTableStaging.IsValid()) { _device.DestroyBuffer(_rayTableStaging); }
	}

	RGTextureHandle CircularOccluderAoPass::AddPasses(RenderGraph& graph, const RenderView& view,
		const RGTextureHandle sceneDepth, const RGTextureHandle gbufferNormal, const CircularOccluderAoSettings& settings)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };

		// 詰めたバッファの MIP 数: 短辺が 1 になる段まで・最大 8(メインが読む MIP は標本の配置の広がりで決まる)。
		const uint32_t mipCount{ std::clamp(static_cast<uint32_t>(std::bit_width((std::min)(width, height))), 1u, kMaxPackedMipLevels) };
		const int32_t filterMode{ std::clamp(GCVarOccluderAoFilter.Get(), 0, 2) };

		OccluderAoPassConstants baseConstants{};
		FillConstants(baseConstants, width, height, mipCount, SeedFromNoiseIndex(settings.temporalNoiseIndex),
			view.GetWorldToView(), view.GetViewToClip());
		baseConstants.writeFinalTerm = filterMode == 0 ? 1u : 0u;
		baseConstants.input0Index = rhi::InvalidBindlessIndex;
		baseConstants.input1Index = rhi::InvalidBindlessIndex;
		baseConstants.input2Index = rhi::InvalidBindlessIndex;
		baseConstants.output0Index = rhi::InvalidBindlessIndex;
		baseConstants.output1Index = rhi::InvalidBindlessIndex;
		baseConstants.output2Index = rhi::InvalidBindlessIndex;
		baseConstants.output3Index = rhi::InvalidBindlessIndex;
		baseConstants.output4Index = rhi::InvalidBindlessIndex;
		baseConstants.output5Index = rhi::InvalidBindlessIndex;
		baseConstants.output6Index = rhi::InvalidBindlessIndex;
		baseConstants.output7Index = rhi::InvalidBindlessIndex;

		// ---- 遮蔽 LUT(初回だけ GPU へ写す。以後は SRV 読み)。 ----
		const RGBufferHandle rayTable{ graph.ImportBuffer(u8"SsaoOccluderRayTable", _rayTable, _device.GetBufferDesc(_rayTable),
			_rayTableAccess, rhi::PipelineAccess::SrvCompute) };
		_rayTableAccess = rhi::PipelineAccess::SrvCompute;
		if (!_rayTableUploaded)
		{
			_rayTableUploaded = true;
			struct UploadPassData final
			{
				RGBufferWriteAccess dst{};
			};
			(void)graph.AddComputePass<UploadPassData>(u8"SsaoOccluderRayTableUpload",
				[&](ComputePassBuilder& builder, UploadPassData& data)
				{
					data.dst = builder.Write(rayTable, rhi::PipelineAccess::CopyDst);
				},
				[staging = _rayTableStaging, bytes = _device.GetBufferDesc(_rayTable).sizeInBytes](
					const RenderGraphRegistry& registry, const UploadPassData& data, rhi::CommandContext& commandContext)
				{
					commandContext.CopyBuffer(registry.GetBuffer(data.dst), 0, staging, 0, bytes);
				});
		}

		// ---- 作業テクスチャ(すべてトランジェント)。 ----
		// 線形深度 + 粗い法線を詰めた 32 bit の MIP 列。整数フォーマットは SM 6.6 で SampleLevel / Gather できないので、
		// R32_Float に置いてシェーダが asuint / asfloat で読み書きする(元実装の README の回避策)。
		rhi::TextureDesc packedDesc{};
		packedDesc.width = width;
		packedDesc.height = height;
		packedDesc.format = rhi::TextureFormat::R32_Float;
		packedDesc.numMipLevels = static_cast<uint8_t>(mipCount);
		packedDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle packedData{ graph.CreateTexture(u8"OccluderAoPackedData", packedDesc) };

		const auto makeAoTexture = [&](const char8_t* name, const rhi::TextureFormat format) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		// 最終の AO term(可視率 × 255。GTAO と同じ契約)。
		const RGTextureHandle aoTerm{ makeAoTexture(u8"OccluderAoTerm", rhi::TextureFormat::R8_Uint) };

		// ---- パス 1: プリパス(深度 + 法線 → 詰めた MIP 列。同じスレッドが全 MIP を書く)。 ----
		struct PrepassData final
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureUAV packedMips[kMaxPackedMipLevels]{};
		};
		(void)graph.AddComputePass<PrepassData>(
			u8"OccluderAoPrepass",
			[&](ComputePassBuilder& builder, PrepassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.normal = builder.Read(graph.CreateSRV(gbufferNormal));
				for (uint16_t mip{ 0 }; mip < mipCount; ++mip)
				{
					passData.packedMips[mip] = builder.Write(graph.CreateUAV(packedData, RGTextureSubresourceRange::Mip(mip)));
				}
			},
			[device = &_device, pipeline = _prepassPipeline, constants = baseConstants, width, height, mipCount](
				const RenderGraphRegistry& registry, const PrepassData& passData, rhi::CommandContext& commandContext)
			{
				OccluderAoPassConstants passConstants{ constants };
				passConstants.input0Index = registry.GetSrvIndex(passData.depth);
				passConstants.input1Index = registry.GetSrvIndex(passData.normal);
				uint32_t* const outputs[kMaxPackedMipLevels]{ &passConstants.output0Index, &passConstants.output1Index,
					&passConstants.output2Index, &passConstants.output3Index, &passConstants.output4Index,
					&passConstants.output5Index, &passConstants.output6Index, &passConstants.output7Index };
				for (uint32_t mip{ 0 }; mip < mipCount; ++mip) // mipCount 以上の MIP はシェーダが書かない(無効 index のまま)
				{
					*outputs[mip] = registry.GetUavIndex(passData.packedMips[mip]);
				}
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, passConstants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		// ---- パス 2: メイン(遮蔽率)。フィルタが続くなら R8_Unorm の作業テクスチャへ、続かないなら最終の AO term へ直接書く。 ----
		const RGTextureHandle mainOutput{ filterMode == 0 ? aoTerm : makeAoTexture(u8"OccluderAoRaw", rhi::TextureFormat::R8_Unorm) };
		const int32_t qualityLevel{ std::clamp(settings.qualityLevel, 0, 3) };
		struct MainPassData final
		{
			RGTextureSRV packedData{};
			RGTextureSRV normal{};
			RGBufferReadAccess rayTable{};
			RGTextureUAV occlusion{};
		};
		(void)graph.AddComputePass<MainPassData>(
			u8"OccluderAoMain",
			[&](ComputePassBuilder& builder, MainPassData& passData)
			{
				passData.packedData = builder.Read(graph.CreateSRV(packedData));
				passData.normal = builder.Read(graph.CreateSRV(gbufferNormal));
				passData.rayTable = builder.Read(rayTable, rhi::PipelineAccess::SrvCompute);
				passData.occlusion = builder.Write(graph.CreateUAV(mainOutput));
			},
			[device = &_device, pipeline = _mainPipelines[qualityLevel], constants = baseConstants, width, height](
				const RenderGraphRegistry& registry, const MainPassData& passData, rhi::CommandContext& commandContext)
			{
				OccluderAoPassConstants passConstants{ constants };
				passConstants.input0Index = registry.GetSrvIndex(passData.packedData);
				passConstants.input1Index = registry.GetSrvIndex(passData.normal);
				passConstants.input2Index = registry.GetSrvIndex(passData.rayTable);
				passConstants.output0Index = registry.GetUavIndex(passData.occlusion);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, passConstants);
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			});
		if (filterMode == 0)
		{
			return aoTerm;
		}

		// ---- パス 3: フィルタ(深度と法線を見る疎なぼかし → 最終の AO term)。 ----
		struct FilterPassData final
		{
			RGTextureSRV packedData{};
			RGTextureSRV occlusion{};
			RGTextureUAV aoTerm{};
		};
		(void)graph.AddComputePass<FilterPassData>(
			u8"OccluderAoFilter",
			[&](ComputePassBuilder& builder, FilterPassData& passData)
			{
				passData.packedData = builder.Read(graph.CreateSRV(packedData));
				passData.occlusion = builder.Read(graph.CreateSRV(mainOutput));
				passData.aoTerm = builder.Write(graph.CreateUAV(aoTerm));
			},
			[device = &_device, pipeline = _filterPipelines[filterMode - 1], constants = baseConstants, width, height](
				const RenderGraphRegistry& registry, const FilterPassData& passData, rhi::CommandContext& commandContext)
			{
				OccluderAoPassConstants passConstants{ constants };
				passConstants.input0Index = registry.GetSrvIndex(passData.packedData);
				passConstants.input1Index = registry.GetSrvIndex(passData.occlusion);
				passConstants.output0Index = registry.GetUavIndex(passData.aoTerm);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, passConstants);
				// 1 スレッドが 2x2 画素(16x16 タイル / グループ)。
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			});

		return aoTerm;
	}
}
