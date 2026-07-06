#include "ShadowPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cmath>
#include <cstring>

// per-view 定数(b1)の生成ミラー(カスケードのライト viewProj を transient で供給する)。
#include <Passes/ShadowDepth.VsShadowDepth.g.h>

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

	ShadowPass::ShadowPass(rhi::Device& device, ShaderLibrary& shaders)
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
	}

	ShadowPass::~ShadowPass()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	ShadowOutput ShadowPass::AddPasses(RenderGraph& graph, const RenderView& mainView,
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

		// ---- practical split scheme(log/uniform を splitLambda でブレンド)。 ----
		constexpr uint32_t kCount{ ShadowOutput::kCascadeCount };
		float splits[kCount + 1]{};
		splits[0] = nearPlane;
		for (uint32_t i{ 1 }; i <= kCount; ++i)
		{
			const float t{ static_cast<float>(i) / static_cast<float>(kCount) };
			const float logSplit{ nearPlane * std::pow(farPlane / nearPlane, t) };
			const float uniformSplit{ nearPlane + (farPlane - nearPlane) * t };
			splits[i] = _settings.splitLambda * logSplit + (1.0f - _settings.splitLambda) * uniformSplit;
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

			const Span<DrawPacket> shadowPackets{ graph.AllocateFrameArray<DrawPacket>(packets.size()) };
			if (!packets.empty())
			{
				std::memcpy(shadowPackets.data(), packets.data(), packets.size() * sizeof(DrawPacket));
			}
			for (DrawPacket& packet : shadowPackets)
			{
				packet.state.pipeline = _pipeline;                    // depth-only(マテリアル PSO を置換)
				packet.state.viewConstants = viewConstants.gpuAddress; // b1 = このカスケードのライト viewProj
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
				[](const RenderGraphRegistry& /*registry*/, const ShadowPassData& passData, rhi::CommandContext& commandContext)
				{
					for (const DrawPacket& packet : passData.packets)
					{
						packet.Execute(commandContext);
					}
				}) };
			output.maps[cascade] = pass.depth;
		}

		output.count = kCount;
		return output;
	}
}
