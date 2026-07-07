#include "ShadowRenderer.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <cmath>
#include <cstring>

// per-view 定数(b1)の生成ミラー(カスケードのライト viewProj を transient で供給する)。
#include <Passes/ShadowDepth.VsShadowDepth.g.h>
// SDSM 深度リダクションのパス定数ミラー。
#include <Passes/DepthReduce.CsDepthReduce.g.h>
// ポイントライト距離マップのパス定数ミラー。
#include <Passes/ShadowDistance.PsShadowDistance.g.h>

namespace zen
{
	namespace shadowgen = generated::targets::windows_dx12;

	namespace
	{
		float Dot3(const Vector3f& a, const Vector3f& b)
		{
			return a.GetX() * b.GetX() + a.GetY() * b.GetY() + a.GetZ() * b.GetZ();
		}

		/**
		* ライトの world→view(列優先・列ベクトル。行 = right/up/back、平行移動 = -dot(axis, eye))。
		* ReflectionProbe キャプチャの面ビューと同じ組み立て。
		*/
		Matrix44f MakeLightView(const Vector3f& right, const Vector3f& up, const Vector3f& back, const Vector3f& eye)
		{
			float m[16]{};
			m[0] = right.GetX(); m[4] = right.GetY(); m[8] = right.GetZ();  m[12] = -Dot3(right, eye);
			m[1] = up.GetX();    m[5] = up.GetY();    m[9] = up.GetZ();     m[13] = -Dot3(up, eye);
			m[2] = back.GetX();  m[6] = back.GetY();  m[10] = back.GetZ();  m[14] = -Dot3(back, eye);
			m[15] = 1.0f;
			Matrix44f result{};
			std::memcpy(&result, m, sizeof(m));
			return result;
		}

		/** 透視投影(RH・標準 Z・正方形)。前方(-viewZ)∈[near,far] → z∈[0,1]。スポット/ポイント面用。 */
		Matrix44f MakePerspectiveStandardZ(float fovYRadians, float nearZ, float farZ)
		{
			const float cot{ 1.0f / std::tan(0.5f * fovYRadians) };
			float m[16]{};
			m[0] = cot;
			m[5] = cot;
			m[10] = -farZ / (farZ - nearZ);          // z' = (-viewZ - near) * far / ((far-near) * -viewZ)
			m[11] = -1.0f;                            // w = -viewZ
			m[14] = -farZ * nearZ / (farZ - nearZ);
			Matrix44f result{};
			std::memcpy(&result, m, sizeof(m));
			return result;
		}

		/** 対称 ortho(RH・標準 Z)。view 空間 [-radius,+radius]²、前方(-viewZ)∈[0,farZ] → z∈[0,1]。 */
		Matrix44f MakeOrthoStandardZ(float radius, float farZ)
		{
			float m[16]{};
			m[0] = 1.0f / radius;
			m[5] = 1.0f / radius;
			m[10] = -1.0f / farZ; // viewZ は前方が負 → z' = -viewZ/farZ
			m[15] = 1.0f;
			Matrix44f result{};
			std::memcpy(&result, m, sizeof(m));
			return result;
		}
	}

	ShadowRenderer::ShadowRenderer(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// depth-only PSO。カリング無し(片面ジオメトリのキャスターも拾う)、パンケーキング
		// (depthClipEnable=false)、slope-scaled バイアスはラスタライザで掛ける(標準 Z なので正)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.ShadowDepth", "VsShadowDepth");
		desc.pixelShader = shaders.GetBytecode("Passes.ShadowDepth", "PsShadowDepth");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.raster.depthClipEnable = false;
		desc.raster.depthBias = _settings.depthBias;
		desc.raster.slopeScaledDepthBias = _settings.slopeScaledDepthBias;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
		desc.numColorTargets = 0;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"ShadowDepthPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);

		// ポイントライト距離マップ PSO(R16F 正規化距離 + D32。標準 Z・透視 90°)。
		rhi::GraphicsPipelineDesc distanceDesc{};
		distanceDesc.vertexShader = shaders.GetBytecode("Passes.ShadowDistance", "VsShadowDistance");
		distanceDesc.pixelShader = shaders.GetBytecode("Passes.ShadowDistance", "PsShadowDistance");
		distanceDesc.topology = rhi::PrimitiveTopology::TriangleList;
		distanceDesc.raster.cullMode = rhi::CullMode::None;
		distanceDesc.depthStencil.depthTestEnable = true;
		distanceDesc.depthStencil.depthWriteEnable = true;
		distanceDesc.depthStencil.depthCompareOp = rhi::CompareOp::Less;
		distanceDesc.numColorTargets = 1;
		distanceDesc.colorFormats[0] = rhi::TextureFormat::R16_Float;
		distanceDesc.depthFormat = rhi::TextureFormat::D32_Float;
		distanceDesc.debugName = u8"ShadowDistancePipeline";
		_distancePipeline = device.CreateGraphicsPipeline(distanceDesc);

		// ---- SDSM: 深度 min/max リダクション(CS)と readback リング。 ----
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc csDesc{};
			csDesc.computeShader = shaders.GetBytecode("Passes.DepthReduce", entryPoint);
			csDesc.debugName = debugName;
			return device.CreateComputePipeline(csDesc);
		};
		_reduceInitPipeline = makeComputePipeline("CsDepthReduceInit", u8"SdsmReduceInitPipeline");
		_reducePipeline = makeComputePipeline("CsDepthReduce", u8"SdsmReducePipeline");
		// バッファは view ごとに遅延生成する(GetOrCreateSdsmState。複数ビューでのスロット衝突防止)。
	}

	ShadowRenderer::~ShadowRenderer()
	{
		if (_distancePipeline.IsValid()) { _device.DestroyPipeline(_distancePipeline); }
		for (auto& [viewId, state] : _sdsmStates)
		{
			if (state.readback.IsValid()) { _device.DestroyBuffer(state.readback); }
			if (state.minMax.IsValid()) { _device.DestroyBuffer(state.minMax); }
		}
		if (_reducePipeline.IsValid()) { _device.DestroyPipeline(_reducePipeline); }
		if (_reduceInitPipeline.IsValid()) { _device.DestroyPipeline(_reduceInitPipeline); }
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	ShadowRenderer::SdsmViewState& ShadowRenderer::GetOrCreateSdsmState(uint64_t viewId)
	{
		if (const auto it{ _sdsmStates.find(viewId) }; it != _sdsmStates.end())
		{
			return it->second;
		}

		SdsmViewState state{};
		rhi::BufferDesc minMaxDesc{};
		minMaxDesc.sizeInBytes = 8; // uint×2(minBits/maxBits)
		minMaxDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
		minMaxDesc.memory = rhi::MemoryAccess::GpuOnly;
		minMaxDesc.debugName = u8"SdsmDepthMinMax";
		state.minMax = _device.CreateBuffer(minMaxDesc);

		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = 8ull * rhi::MaxFramesInFlight; // フレームリング(スロット=frameIndex % N)
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"SdsmDepthMinMaxReadback";
		state.readback = _device.CreateBuffer(readbackDesc);

		return _sdsmStates.emplace(viewId, state).first->second;
	}

	void ShadowRenderer::AddDepthReducePasses(RenderGraph& graph, RGTextureHandle sceneDepth, const RenderView& view)
	{
		if (!_settings.sdsm)
		{
			return;
		}
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		const uint64_t frameIndex{ view.FrameIndex() };
		SdsmViewState& state{ GetOrCreateSdsmState(view.ViewId()) }; // per-view(衝突・二重 import 防止)

		const RGBufferHandle minMax{ graph.ImportBuffer(u8"SdsmDepthMinMax", state.minMax,
			_device.GetBufferDesc(state.minMax), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::CopySrc) };

		// ---- 初期化(min=FLT_MAX / max=0)。 ----
		struct InitPassData
		{
			RGBufferHandle buffer{};
		};
		const InitPassData& init{ graph.AddComputePass<InitPassData>(
			u8"SdsmReduceInit",
			[&](RenderGraphBuilder& builder, InitPassData& passData)
			{
				passData.buffer = builder.Write(minMax, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reduceInitPipeline](
				const RenderGraphRegistry& registry, const InitPassData& passData, rhi::CommandContext& commandContext)
			{
				shadowgen::gDepthReduceCB constants{};
				constants.outputUavIndex = device->GetUavIndex(registry.GetBuffer(passData.buffer));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		// ---- リダクション本体(16×16 グループで groupshared 縮約 → グローバル atomic)。 ----
		struct ReducePassData
		{
			RGTextureHandle depth{};
			RGBufferHandle buffer{};
		};
		const ReducePassData& reduce{ graph.AddComputePass<ReducePassData>(
			u8"SdsmReduce",
			[&](RenderGraphBuilder& builder, ReducePassData& passData)
			{
				passData.depth = builder.Read(sceneDepth, rhi::PipelineAccess::SrvCompute);
				passData.buffer = builder.Write(init.buffer, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reducePipeline, width, height](
				const RenderGraphRegistry& registry, const ReducePassData& passData, rhi::CommandContext& commandContext)
			{
				shadowgen::gDepthReduceCB constants{};
				constants.depthTextureIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
				constants.outputUavIndex = device->GetUavIndex(registry.GetBuffer(passData.buffer));
				constants.width = width;
				constants.height = height;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			}) };

		// ---- readback リングの今フレームスロットへコピー(読み出しは MaxFramesInFlight 後の build 時)。 ----
		struct ReadbackPassData
		{
			RGBufferHandle buffer{};
		};
		(void)graph.AddComputePass<ReadbackPassData>(
			u8"SdsmReadback",
			[&](RenderGraphBuilder& builder, ReadbackPassData& passData)
			{
				passData.buffer = builder.Read(reduce.buffer, rhi::PipelineAccess::CopySrc);
				builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
			},
			[readback = state.readback, slotOffset = (frameIndex % rhi::MaxFramesInFlight) * 8ull](
				const RenderGraphRegistry& registry, const ReadbackPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.CopyBuffer(readback, slotOffset, registry.GetBuffer(passData.buffer), 0, 8);
			});
	}

	ShadowRenderer::LocalShadowOutput ShadowRenderer::AddLocalLightShadowPasses(RenderGraph& graph,
		const SpotLightFeature* spotLights, const PointLightFeature* pointLights, Span<const DrawPacket> packets)
	{
		LocalShadowOutput output{};

		// packet 複製(pipeline/b1 クリア=パス先頭で set-once する規約。CSM と同じ)。
		const auto makeClearedPackets = [&]() -> Span<DrawPacket>
		{
			const Span<DrawPacket> copy{ graph.AllocateFrameArray<DrawPacket>(packets.size()) };
			if (!packets.empty())
			{
				std::memcpy(copy.data(), packets.data(), packets.size() * sizeof(DrawPacket));
			}
			for (DrawPacket& packet : copy)
			{
				packet.state.pipeline = rhi::PipelineHandle{};
				packet.state.viewConstants = 0;
			}
			return copy;
		};

		// 面/スポット 1 枚ぶんの b1(viewProj)を transient で供給する。
		const auto makeViewConstants = [&](const Matrix44f& viewProj) -> rhi::GpuVirtualAddress
		{
			shadowgen::gViewParamsCB perView{};
			perView.viewProj = viewProj;
			perView.invViewProj = Matrix44f::Identity;
			perView.prevViewProj = viewProj;
			perView.prevInvViewProj = Matrix44f::Identity;
			const rhi::TransientAllocation allocation{ _device.AllocateTransient(sizeof(perView), 256) };
			std::memcpy(allocation.cpuAddress, &perView, sizeof(perView));
			return allocation.gpuAddress;
		};

		// ---- スポット(GPU バッファ順の先頭 kMaxShadowedSpots 灯。シェーダのライト index と同順)。 ----
		if (spotLights != nullptr)
		{
			for (uint32_t i{ 0 }; i < LocalShadowOutput::kMaxShadowedSpots; ++i)
			{
				GpuSpotLight light{};
				if (!spotLights->TryGetLight(i, light))
				{
					break;
				}
				const Vector3f position{ light.position[0], light.position[1], light.position[2] };
				const Vector3f direction{ light.direction[0], light.direction[1], light.direction[2] };
				const float directionLength{ direction.Length() };
				if (directionLength <= 1.0e-6f)
				{
					break; // 不正な向き(index 対応を保つため以降も打ち切る)
				}
				const Vector3f forward{ direction * (1.0f / directionLength) };
				const Vector3f seed{ (std::abs(forward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
				const Vector3f right{ Vector3f::Cross(seed, forward).NormalizedUnsafe() };
				const Vector3f up{ Vector3f::Cross(forward, right) };
				const Vector3f back{ -forward.GetX(), -forward.GetY(), -forward.GetZ() };

				// 円錐の外角ぴったりの透視(fov = 2·acos(cosOuter))。far = 減衰半径。
				const float cosOuter{ std::fmin(std::fmax(light.cosOuter, -1.0f), 1.0f) };
				const float fov{ 2.0f * std::acos(cosOuter) };
				const float farZ{ std::fmax(light.radius, 0.5f) };
				const Matrix44f viewProj{
					MakePerspectiveStandardZ(fov, 0.05f, farZ) * MakeLightView(right, up, back, position) };
				output.spotMatrices[i] = viewProj;

				const rhi::GpuVirtualAddress viewConstants{ makeViewConstants(viewProj) };
				const Span<DrawPacket> shadowPackets{ makeClearedPackets() };

				rhi::TextureDesc depthDesc{};
				depthDesc.width = 1024;
				depthDesc.height = 1024;
				depthDesc.format = rhi::TextureFormat::D32_Float;
				depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
				depthDesc.clearDepth = 1.0f;
				const RGTextureHandle shadowMap{ graph.CreateTexture(u8"SpotShadow", depthDesc) };

				struct SpotPassData
				{
					RGTextureHandle depth{};
					Span<const DrawPacket> packets{};
				};
				const SpotPassData& pass{ graph.AddRasterPass<SpotPassData>(
					u8"SpotShadow",
					[&](RenderGraphBuilder& builder, SpotPassData& passData)
					{
						passData.depth = builder.UseDepthTarget(shadowMap, rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
						passData.packets = Span<const DrawPacket>{ shadowPackets.data(), shadowPackets.size() };
					},
					[pipeline = _pipeline, viewConstants](
						const RenderGraphRegistry&, const SpotPassData& passData, rhi::CommandContext& commandContext)
					{
						commandContext.SetPipeline(pipeline);
						commandContext.SetViewConstants(viewConstants);
						for (const DrawPacket& packet : passData.packets)
						{
							packet.Execute(commandContext);
						}
					}) };
				output.spotMaps[i] = pass.depth;
				output.spotCount = i + 1;
			}
		}

		// ---- ポイント(先頭 1 灯・6 面の正規化距離マップ)。面基底は probe capture と同一規約。 ----
		GpuPointLight pointLight{};
		if (pointLights != nullptr && pointLights->TryGetLight(0, pointLight))
		{
			struct FaceBasis final
			{
				Vector3f right;
				Vector3f up;
				Vector3f forward;
			};
			// ライティング側(DeferredLighting.slang の kPointFaces)と**完全一致**させること。
			static const FaceBasis kFaces[LocalShadowOutput::kPointFaces]{
				{ { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } },   // +X
				{ { 0.0f, 0.0f, 1.0f },  { 0.0f, 1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f } },  // -X
				{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },  // +Y
				{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, 1.0f },  { 0.0f, -1.0f, 0.0f } }, // -Y
				{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, 1.0f } },  // +Z
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, -1.0f } }, // -Z
			};

			const Vector3f position{ pointLight.position[0], pointLight.position[1], pointLight.position[2] };
			const float range{ std::fmax(pointLight.radius, 0.25f) };
			constexpr float kHalfPi{ 1.5707963267948966f };
			const Matrix44f proj{ MakePerspectiveStandardZ(kHalfPi, 0.05f, range) };

			for (uint32_t face{ 0 }; face < LocalShadowOutput::kPointFaces; ++face)
			{
				const FaceBasis& basis{ kFaces[face] };
				const Vector3f back{ -basis.forward.GetX(), -basis.forward.GetY(), -basis.forward.GetZ() };
				const Matrix44f viewProj{ proj * MakeLightView(basis.right, basis.up, back, position) };
				const rhi::GpuVirtualAddress viewConstants{ makeViewConstants(viewProj) };
				const Span<DrawPacket> shadowPackets{ makeClearedPackets() };

				rhi::TextureDesc distanceDesc{};
				distanceDesc.width = 512;
				distanceDesc.height = 512;
				distanceDesc.format = rhi::TextureFormat::R16_Float;
				distanceDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				const RGTextureHandle distanceMap{ graph.CreateTexture(u8"PointShadowFace", distanceDesc) };

				rhi::TextureDesc depthDesc{};
				depthDesc.width = 512;
				depthDesc.height = 512;
				depthDesc.format = rhi::TextureFormat::D32_Float;
				depthDesc.usage = rhi::TextureUsage::DepthStencil;
				depthDesc.clearDepth = 1.0f;
				const RGTextureHandle faceDepth{ graph.CreateTexture(u8"PointShadowFaceDepth", depthDesc) };

				struct PointPassData
				{
					RGTextureHandle distance{};
					RGTextureHandle depth{};
					Span<const DrawPacket> packets{};
				};
				const PointPassData& pass{ graph.AddRasterPass<PointPassData>(
					u8"PointShadowFace",
					[&](RenderGraphBuilder& builder, PointPassData& passData)
					{
						// クリア=1(最遠)。ジオメトリ無しの方向は「遮蔽なし」に落ちる。
						passData.distance = builder.UseColorTarget(distanceMap, rhi::RenderTargetAction::Clear_Store,
							LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f });
						passData.depth = builder.UseDepthTarget(faceDepth, rhi::DepthStencilTargetAction::Clear_DontStore, 1.0f);
						passData.packets = Span<const DrawPacket>{ shadowPackets.data(), shadowPackets.size() };
					},
					[device = &_device, pipeline = _distancePipeline, viewConstants,
						lightX = position.GetX(), lightY = position.GetY(), lightZ = position.GetZ(), invRange = 1.0f / range](
						const RenderGraphRegistry&, const PointPassData& passData, rhi::CommandContext& commandContext)
					{
						shadowgen::gShadowDistanceCB constants{};
						constants.lightPosition = Vector3f{ lightX, lightY, lightZ };
						constants.invRange = invRange;
						commandContext.SetPipeline(pipeline);
						commandContext.SetViewConstants(viewConstants);
						UploadPassConstants(*device, commandContext, constants);
						for (const DrawPacket& packet : passData.packets)
						{
							packet.Execute(commandContext);
						}
					}) };
				output.pointMaps[face] = pass.distance;
			}
			output.pointEnabled = true;
		}

		return output;
	}

	bool ShadowRenderer::TryReadVisibleRange(uint64_t viewId, uint64_t frameIndex, float nearPlane,
		float& outMinDistance, float& outMaxDistance) const
	{
		if (frameIndex < rhi::MaxFramesInFlight)
		{
			return false; // リング一周前は未確定(初期値ゼロ)
		}
		const auto it{ _sdsmStates.find(viewId) };
		if (it == _sdsmStates.end())
		{
			return false; // このビューのリダクションはまだ走っていない
		}
		const void* mapped{ _device.GetMappedAddress(it->second.readback) };
		if (mapped == nullptr)
		{
			return false;
		}
		// このスロットは MaxFramesInFlight 前のフレームが書いたもの(BeginFrame が GPU 完了を待機済み)。
		// 今フレームの copy は build より後に実行されるので読み出しと競合しない。
		const uint64_t slot{ frameIndex % rhi::MaxFramesInFlight };
		uint32_t bits[2];
		std::memcpy(bits, static_cast<const uint8_t*>(mapped) + slot * 8, sizeof(bits));
		if (bits[1] == 0 || bits[0] == 0x7F7FFFFFu)
		{
			return false; // ジオメトリ無し(初期値のまま)
		}
		float minDepth, maxDepth;
		std::memcpy(&minDepth, &bits[0], sizeof(minDepth));
		std::memcpy(&maxDepth, &bits[1], sizeof(maxDepth));
		if (minDepth <= 0.0f || maxDepth <= 0.0f)
		{
			return false;
		}
		// reverse-Z(無限遠): view 距離 = near / depth。max(depth) = 最近、min(depth) = 最遠。
		outMinDistance = nearPlane / maxDepth;
		outMaxDistance = nearPlane / minDepth;
		return outMinDistance < outMaxDistance;
	}

	ShadowOutput ShadowRenderer::AddPasses(RenderGraph& graph, const RenderView& mainView,
		const Vector3f& lightDirection, Span<const DrawPacket> packets)
	{
		ShadowOutput output{};

		// ---- カメラの基底と射影パラメータを行列から復元する。 ----
		float v[16];
		const Matrix44f viewToWorld{ mainView.WorldToView().InverseFast() };
		std::memcpy(v, &viewToWorld, sizeof(v));
		const Vector3f camPos{ v[12], v[13], v[14] };
		const Vector3f camRight{ v[0], v[1], v[2] };
		const Vector3f camUp{ v[4], v[5], v[6] };
		const Vector3f camForward{ -v[8], -v[9], -v[10] };

		float p[16];
		std::memcpy(p, &mainView.ViewToClip(), sizeof(p));
		if (p[0] == 0.0f || p[5] == 0.0f)
		{
			return output; // 射影未設定
		}
		const float tanHalfX{ 1.0f / p[0] };
		const float tanHalfY{ 1.0f / p[5] };
		const float nearPlane{ p[14] }; // PerspectiveInfiniteReverseRh の列3 z 成分 = near
		const float farPlane{ _settings.distance };
		if (nearPlane <= 0.0f || farPlane <= nearPlane)
		{
			return output;
		}

		// ---- ライトの正規直交基底。 ----
		const float lightLen{ lightDirection.Length() };
		if (lightLen <= 1.0e-6f)
		{
			return output;
		}
		const Vector3f lightForward{ lightDirection * (1.0f / lightLen) };
		const Vector3f seed{ (std::abs(lightForward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
		const Vector3f lightRight{ Vector3f::Cross(seed, lightForward).NormalizedUnsafe() };
		const Vector3f lightUp{ Vector3f::Cross(lightForward, lightRight) };
		const Vector3f lightBack{ -lightForward.GetX(), -lightForward.GetY(), -lightForward.GetZ() };

		// ---- SDSM: 深度リダクション(MaxFramesInFlight 遅延)の可視レンジへ分割をタイトフィット。 ----
		// 指数ステップ(×1.2)で量子化してレンジをフレーム間で安定させる(テクセルスナップと併せて
		// ちらつき防止。生の min/max を使うと毎フレーム球半径が変わりスナップが無効化される)。
		float rangeNear{ nearPlane };
		float rangeFar{ farPlane };
		if (_settings.sdsm)
		{
			float visibleMin{ 0.0f };
			float visibleMax{ 0.0f };
			if (TryReadVisibleRange(mainView.ViewId(), mainView.FrameIndex(), nearPlane, visibleMin, visibleMax))
			{
				// ヒステリシス: 拡大(min 減少 / max 増加)は即時(影の欠けは許容しない)、縮小は
				// 10%/frame に制限。カーテン通過などで視界が急変してもカスケードが 1 フレームで跳ばない。
				SdsmViewState& state{ GetOrCreateSdsmState(mainView.ViewId()) };
				if (state.rangeValid)
				{
					visibleMin = std::fmin(visibleMin, state.smoothedMin * 1.10f);
					visibleMax = std::fmax(visibleMax, state.smoothedMax * 0.90f);
				}
				state.smoothedMin = visibleMin;
				state.smoothedMax = visibleMax;
				state.rangeValid = true;

				const float step{ std::log(1.2f) };
				visibleMin = std::exp(std::floor(std::log(std::fmax(visibleMin, nearPlane)) / step) * step);
				visibleMax = std::exp(std::ceil(std::log(std::fmax(visibleMax, visibleMin)) / step) * step);
				rangeNear = std::fmax(visibleMin, nearPlane);
				rangeFar = std::fmin(std::fmax(visibleMax, rangeNear * 1.5f), farPlane);
				if (rangeFar <= rangeNear)
				{
					rangeNear = nearPlane;
					rangeFar = farPlane; // クランプが衝突(極端な近距離のみ等)はフォールバック
				}
			}
		}

		// ---- practical split scheme(log/uniform を splitLambda でブレンド)。 ----
		constexpr uint32_t kCount{ ShadowOutput::kCascadeCount };
		float splits[kCount + 1]{};
		splits[0] = rangeNear;
		for (uint32_t i{ 1 }; i <= kCount; ++i)
		{
			const float t{ static_cast<float>(i) / static_cast<float>(kCount) };
			const float logSplit{ rangeNear * std::pow(rangeFar / rangeNear, t) };
			const float uniformSplit{ rangeNear + (rangeFar - rangeNear) * t };
			splits[i] = _settings.splitLambda * logSplit + (1.0f - _settings.splitLambda) * uniformSplit;
		}
		// シェーダのカスケード選択(ビュー深度 vs 分割距離)用に far 側の分割距離を出力する。
		output.nearPlane = nearPlane;
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			output.splits[i] = splits[i + 1];
		}

		const float k2{ tanHalfX * tanHalfX + tanHalfY * tanHalfY };

		for (uint32_t cascade{ 0 }; cascade < kCount; ++cascade)
		{
			const float sliceNear{ splits[cascade] };
			const float sliceFar{ splits[cascade + 1] };

			// ---- スライスのバウンディングスフィア(安定化フィットの核)。 ----
			// 中心はビュー中心レイ上: 8 隅への距離が釣り合う深度は z* = (n+f)/2 × (1+k²)(k²=tan²x+tan²y)。
			// スライスに収まるようクランプし、半径は 8 隅への最大距離。半径を量子化してフレーム間で安定させる。
			const float centerZ{ std::fmin(std::fmax(0.5f * (sliceNear + sliceFar) * (1.0f + k2), sliceNear), sliceFar) };
			const Vector3f sphereCenterRaw{ camPos + camForward * centerZ };
			float radius{ 0.0f };
			for (uint32_t corner{ 0 }; corner < 8; ++corner)
			{
				const float d{ (corner & 4u) ? sliceFar : sliceNear };
				const float sx{ (corner & 1u) ? 1.0f : -1.0f };
				const float sy{ (corner & 2u) ? 1.0f : -1.0f };
				const Vector3f pointWorld{ camPos + camForward * d
					+ camRight * (sx * d * tanHalfX) + camUp * (sy * d * tanHalfY) };
				const float dist{ (pointWorld - sphereCenterRaw).Length() };
				radius = (dist > radius) ? dist : radius;
			}
			radius = std::ceil(radius * 16.0f) / 16.0f;

			// ---- テクセルスナップ(ライト基底の XY をテクセルグリッドへ丸める)→ ちらつき防止。 ----
			const float texelWorldSize{ (2.0f * radius) / static_cast<float>(_settings.resolution) };
			Vector3f sphereCenter{ sphereCenterRaw };
			{
				const float cx{ Dot3(lightRight, sphereCenter) };
				const float cy{ Dot3(lightUp, sphereCenter) };
				const float snappedX{ std::floor(cx / texelWorldSize) * texelWorldSize };
				const float snappedY{ std::floor(cy / texelWorldSize) * texelWorldSize };
				sphereCenter += lightRight * (snappedX - cx) + lightUp * (snappedY - cy);
			}

			// ---- ライト view + ortho(標準 Z)。near はライト後方へ casterMargin ぶん引く。 ----
			const Vector3f eye{ sphereCenter - lightForward * (radius + _settings.casterMargin) };
			const float farZ{ 2.0f * radius + _settings.casterMargin };
			const Matrix44f lightView{ MakeLightView(lightRight, lightUp, lightBack, eye) };
			const Matrix44f lightProj{ MakeOrthoStandardZ(radius, farZ) };

			output.cascades[cascade].viewProj = lightProj * lightView;
			output.cascades[cascade].texelWorldSize = texelWorldSize;

			// ---- 深度パス: transient の b1(カスケード viewProj)を作り、packet を PSO/b1 差し替えで再実行。 ----
			shadowgen::gViewParamsCB perView{};
			perView.viewProj = output.cascades[cascade].viewProj;
			perView.invViewProj = Matrix44f::Identity; // 深度パスでは未使用
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = Matrix44f::Identity;
			const rhi::TransientAllocation viewConstants{ _device.AllocateTransient(sizeof(perView), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(perView));

			// packet 複製時に pipeline/viewConstants を**クリア**し、パス先頭で depth-only PSO と
			// カスケード b1 を 1 回だけ設定する(DrawPacket::Execute は invalid/0 をスキップする仕様)。
			// 「View/Pass constants は pass 側で差し替える」の最小実装(per-packet 上書きをしない)。
			const Span<DrawPacket> shadowPackets{ graph.AllocateFrameArray<DrawPacket>(packets.size()) };
			if (!packets.empty())
			{
				std::memcpy(shadowPackets.data(), packets.data(), packets.size() * sizeof(DrawPacket));
			}
			for (DrawPacket& packet : shadowPackets)
			{
				packet.state.pipeline = rhi::PipelineHandle{};
				packet.state.viewConstants = 0;
			}

			rhi::TextureDesc depthDesc{};
			depthDesc.width = _settings.resolution;
			depthDesc.height = _settings.resolution;
			depthDesc.format = rhi::TextureFormat::D32_Float;
			depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			depthDesc.clearDepth = 1.0f; // 標準 Z: far=1 でクリア
			const RGTextureHandle shadowMap{ graph.CreateTexture(u8"ShadowCascade", depthDesc) };

			struct ShadowPassData
			{
				RGTextureHandle depth{};
				Span<const DrawPacket> packets{};
			};
			const ShadowPassData& pass{ graph.AddRasterPass<ShadowPassData>(
				u8"ShadowCascade",
				[&](RenderGraphBuilder& builder, ShadowPassData& passData)
				{
					passData.depth = builder.UseDepthTarget(shadowMap, rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
					passData.packets = Span<const DrawPacket>{ shadowPackets.data(), shadowPackets.size() };
				},
				[pipeline = _pipeline, cascadeViewConstants = viewConstants.gpuAddress](
					const RenderGraphRegistry& /*registry*/, const ShadowPassData& passData, rhi::CommandContext& commandContext)
				{
					commandContext.SetPipeline(pipeline);                    // depth-only PSO(全 packet 共通)
					commandContext.SetViewConstants(cascadeViewConstants);   // b1 = このカスケードのライト viewProj
					for (const DrawPacket& packet : passData.packets)
					{
						packet.Execute(commandContext); // pipeline/viewConstants はクリア済み=上の設定が生きる
					}
				}) };
			output.maps[cascade] = pass.depth;
		}

		output.count = kCount;
		return output;
	}
}
