#include "ViewAxesPass.h"
#include "ZnCore/Math/Vector3.h"
#include "ZnRenderCore/RenderGraph/RenderGraphHandle.h"
#include "ZnRenderCore/RenderGraph/RenderGraphRegistry.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/MathUtility.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/ViewAxes.PsViewAxes.g.h>

#include <ZnRenderCore/ViewAxesWidget.h> // 2D 配置とホバーの単一の真実(ヒットテストと共有)
#include <ZnCore/Math/Vector4.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		// GPU 頂点(24B)。ViewAxes.slang の Load2/Load4(+8) と一致させること。
		struct ViewAxesGpuVertex final
		{
			float position[2]; // NDC
			float color[4];
		};
		static_assert(sizeof(ViewAxesGpuVertex) == 24, "ViewAxesGpuVertex は ViewAxes.slang の 24B レイアウトと一致");

		struct ViewAxesPassRgba final
		{
			float r, g, b, a;
		};

		// 軸配色(GizmoPass と同じパレット。表示値=sRGB 直書き)。
		constexpr ViewAxesPassRgba kViewAxesPassAxisColors[3]{
			{ 0.95f, 0.23f, 0.29f, 1.0f }, // X
			{ 0.55f, 0.84f, 0.11f, 1.0f }, // Y
			{ 0.19f, 0.55f, 0.94f, 1.0f }, // Z
		};

		// レイアウト定数は ViewAxesWidget.h(ヒットテストと共有)。ここは描画専用のセグメント数のみ。
		constexpr uint32_t kCircleSegments{ 24 };

		/** スクリーン px 座標の 2D プリミティブを NDC 頂点列へ積むテッセレータ。 */
		class ViewAxesTessellator final
		{
		public:
			ViewAxesTessellator(std::vector<ViewAxesGpuVertex>& vertices, float width, float height)
				: _vertices{ vertices }, _invWidth{ 1.0f / width }, _invHeight{ 1.0f / height }
			{
			}

			/** 塗り円(三角ファン)。 */
			void Disc(float cx, float cy, float radius, const ViewAxesPassRgba& color)
			{
				for (uint32_t i{ 0 }; i < kCircleSegments; ++i)
				{
					const float t0{ 2.0f * Math::Pi * static_cast<float>(i) / kCircleSegments };
					const float t1{ 2.0f * Math::Pi * static_cast<float>(i + 1) / kCircleSegments };
					Push(cx, cy, color);
					Push(cx + std::cos(t0) * radius, cy + std::sin(t0) * radius, color);
					Push(cx + std::cos(t1) * radius, cy + std::sin(t1) * radius, color);
				}
			}

			/** 太さ付き線分(クアッド)。 */
			void Line(float x0, float y0, float x1, float y1, float width, const ViewAxesPassRgba& color)
			{
				const float dx{ x1 - x0 };
				const float dy{ y1 - y0 };
				const float length{ std::sqrt(dx * dx + dy * dy) };
				if (length < 1.0e-4f)
				{
					return;
				}
				const float half{ width * 0.5f };
				const float nx{ -dy / length * half };
				const float ny{ dx / length * half };
				Push(x0 + nx, y0 + ny, color);
				Push(x1 + nx, y1 + ny, color);
				Push(x1 - nx, y1 - ny, color);
				Push(x0 + nx, y0 + ny, color);
				Push(x1 - nx, y1 - ny, color);
				Push(x0 - nx, y0 - ny, color);
			}

			/**
			* 軸の文字(0=X / 1=Y / 2=Z)をストローク線分で描く。cx/cy = 文字中心。
			* 座標はスクリーン系(y 下向き)の相対 px。フォントを持たないパスなので線で組む。
			*/
			void AxisLetter(uint32_t direction, float cx, float cy, const ViewAxesPassRgba& color)
			{
				constexpr float w{ 2.6f };  // 半幅
				constexpr float h{ 3.6f };  // 半高
				constexpr float stroke{ 1.3f };
				switch (direction)
				{
				case 0: // X
					Line(cx - w, cy - h, cx + w, cy + h, stroke, color);
					Line(cx + w, cy - h, cx - w, cy + h, stroke, color);
					break;
				case 1: // Y
					Line(cx - w, cy - h, cx, cy - 0.2f, stroke, color);
					Line(cx + w, cy - h, cx, cy - 0.2f, stroke, color);
					Line(cx, cy - 0.2f, cx, cy + h, stroke, color);
					break;
				default: // Z
					Line(cx - w, cy - h + 0.6f, cx + w, cy - h + 0.6f, stroke, color);
					Line(cx + w, cy - h, cx - w, cy + h, stroke, color);
					Line(cx - w, cy + h - 0.6f, cx + w, cy + h - 0.6f, stroke, color);
					break;
				}
			}

		private:
			void Push(float px, float py, const ViewAxesPassRgba& color)
			{
				ViewAxesGpuVertex v{};
				v.position[0] = px * _invWidth * 2.0f - 1.0f;
				v.position[1] = 1.0f - py * _invHeight * 2.0f; // スクリーン y 下向き → NDC y 上向き
				v.color[0] = color.r;
				v.color[1] = color.g;
				v.color[2] = color.b;
				v.color[3] = color.a;
				_vertices.push_back(v);
			}

			std::vector<ViewAxesGpuVertex>& _vertices;
			float _invWidth;
			float _invHeight;
		};
	}

	ViewAxesPass::ViewAxesPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// TriangleList の PSO。深度ターゲット無し・深度無視(常に手前)、tonemap 後の LDR(B8G8R8A8)へ
		// ストレートアルファで合成する(GizmoPass と同構成)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.ViewAxes", "VsViewAxes");
		desc.pixelShader = shaders.GetBytecode("Passes.ViewAxes", "PsViewAxes");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::SrcAlpha;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"ViewAxesPipeline";
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
	}

	ViewAxesPass::~ViewAxesPass()
	{
	}

	RGTextureHandle ViewAxesPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor, RenderView& view)
	{
		const float width{ static_cast<float>(view.GetOutputWidth()) };  // 右上配置は出力解像度
		const float height{ static_cast<float>(view.GetOutputHeight()) };

		// 2D 配置はヒットテスト(viewport client)と共有の純関数が単一の真実。
		// ワールド軸のビュー空間像 = WorldToView 回転部の列 i(列優先格納)。
		// カメラは右手系 -Z 前方なので、ビュー空間 z > 0 が「手前(視点側)」。
		const auto columnXyz = [&view](const int32_t i) noexcept
		{
			const Vector4f c{ view.GetWorldToView().GetColumn(i) };
			return Vector3f{ c.GetX(), c.GetY(), c.GetZ() };
		};
		const Vector3f axisView[3]{ columnXyz(0), columnXyz(1), columnXyz(2) };
		const ViewAxesLayout layout{ ComputeViewAxesLayout(axisView, width, height) };
		if (!layout.valid)
		{
			return ldrColor; // 極小 viewport(サムネイル等の保険)には出さない
		}
		const float centerX{ layout.centerX };
		const float centerY{ layout.centerY };

		// ホバー(viewport client が入力で書く)。軸円 = 強調、ウィジェット内 = 背景円でドラッグ可を示す。
		const int32_t hover{ GetViewAxesHover(view.GetViewId()) };

		// 奥から手前へ描く(painter's)。
		ViewAxesLayout::Circle axes[6];
		std::memcpy(axes, layout.circles, sizeof(axes));
		std::sort(axes, axes + layout.circleCount,
			[](const ViewAxesLayout::Circle& l, const ViewAxesLayout::Circle& r) { return l.zToViewer < r.zToViewer; });

		std::vector<ViewAxesGpuVertex> vertices{};
		vertices.reserve(6 * (kCircleSegments * 2 * 3 + 9 * 6) + kCircleSegments * 3);
		ViewAxesTessellator tess{ vertices, width, height };

		// ウィジェットホバー中の背景円(掴める領域の明示。Godot の focused 表示と同じ意図)。
		if (hover != kViewAxesHitNone)
		{
			tess.Disc(centerX, centerY, kViewAxesOuterRadiusPx + kViewAxesCircleRadiusPx,
				ViewAxesPassRgba{ 1.0f, 1.0f, 1.0f, 0.08f });
		}

		// @thirdparty Begin - Godot
		// 奥行きソート・奥行き減光の方式は Godot Engine の ViewportRotationControl
		// (editor/plugins/node_3d_editor_plugin.cpp)を基に移植した。
		// Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
		// Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.
		// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: https://godotengine.org/license
		for (uint32_t i{ 0 }; i < layout.circleCount; ++i)
		{
			const ViewAxesLayout::Circle& axis{ axes[i] };
			const bool positive{ axis.axis < 3 };
			const uint32_t direction{ static_cast<uint32_t>(axis.axis % 3u) };
			const bool hovered{ hover == static_cast<int32_t>(axis.axis) };
			const float circleRadius{ hovered ? kViewAxesCircleRadiusPx * 1.2f : kViewAxesCircleRadiusPx };

			// 奥行き減光: 手前 = 不透明、奥 = 半透明(z ∈ [-1,1] → α ∈ [0.5,1.0])。ホバー中は常に不透明。
			const float alpha{ hovered ? 1.0f : ((axis.zToViewer + 1.0f) * 0.5f) * 0.5f + 0.5f };
			ViewAxesPassRgba color{ kViewAxesPassAxisColors[direction] };
			color.a = alpha;

			if (positive)
			{
				// 正軸: 中心からの軸線 + 塗り円 + 軸の文字。
				tess.Line(centerX, centerY, axis.x, axis.y, kViewAxesLineWidthPx, color);
				tess.Disc(axis.x, axis.y, circleRadius, color);
				tess.AxisLetter(direction, axis.x, axis.y, ViewAxesPassRgba{ 0.0f, 0.0f, 0.0f, alpha });
			}
			else
			{
				// 負軸: 輪郭リング(外周=軸色、内側=暗色)で「向こう側」を示す。ホバー中は塗りで強調。
				ViewAxesPassRgba inner{ color.r * 0.6f, color.g * 0.6f, color.b * 0.6f, alpha };
				tess.Disc(axis.x, axis.y, circleRadius, color);
				if (!hovered)
				{
					tess.Disc(axis.x, axis.y, circleRadius * 0.8f, inner);
				}
			}
		}
		// @thirdparty End - Godot

		if (vertices.empty())
		{
			return ldrColor;
		}

		// ---- transient へ upload して 1 draw。 ----
		const uint32_t vertexCount{ static_cast<uint32_t>(vertices.size()) };
		const rhi::TransientAllocation alloc{
			_device.AllocateTransient(static_cast<uint64_t>(vertexCount) * sizeof(ViewAxesGpuVertex), 16) };
		std::memcpy(alloc.cpuAddress, vertices.data(), static_cast<size_t>(vertexCount) * sizeof(ViewAxesGpuVertex));

		const uint32_t vertexSrv{ alloc.srvIndex };
		const uint32_t vertexOffset{ alloc.offsetInBytes };

		struct ViewAxesPassData
		{
			RGTextureHandle output{};
		};
		const ViewAxesPassData& pass{ graph.AddRasterPass<ViewAxesPassData>(
			u8"ViewAxes",
			[&](RasterPassBuilder& builder, ViewAxesPassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline.For(graph.GetTextureDesc(ldrColor).format), vertexSrv, vertexOffset, vertexCount](
				const RenderGraphRegistry&, const ViewAxesPassData&, rhi::CommandContext& commandContext)
			{
				shadergen::gViewAxesCB constants{};
				constants.vertexBufferSrv = vertexSrv;
				constants.vertexBufferOffset = vertexOffset;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(vertexCount, 1, 0, 0);
			}) };
		return pass.output;
	}
}
