#include "MicroPolyStatsPass.h"
#include "../VisBuffer/MeshletStats.h"
#include "../Pipeline/PipelineCommon.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <array>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/MicroPolyStats.PsMicroPolyStats.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kRows{ 11 };       // MicroPolyStats.slang の kMicroPolyRows
		constexpr uint32_t kLabelChars{ 12 }; // 同 kLabelChars
		constexpr uint32_t kValueChars{ 11 }; // 同 kValueChars
		constexpr uint32_t kFontPixels{ 8 };  // S2H の文字の大きさ

		// 1 列ぶんの 12 値(表の行の順)。MeshletStats の 1 スロットの値から作る。
		using Column = std::array<uint32_t, 12>;

		Column ColumnFromSlot(const std::array<uint32_t, MeshletStats::kValuesPerSlot>& v)
		{
			// [6] 可視インスタンス [7] クラスタの枠の合計(ClusterSlots) [9] 判定した仕事(木の段) [8] 葉 [2] SW クラスタ [0] クラスタ [1] 三角形 [27] 頂点 [4] Masked [10] 根
			const uint32_t clusters{ v[0] };
			const uint32_t sw{ v[2] };
			return Column{ v[6], v[7], v[9], v[8], sw, clusters >= sw ? clusters - sw : 0u, clusters, v[1], v[27], v[4], v[10], 0u };
		}
	}

	MicroPolyStatsPass::MicroPolyStatsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// 表の印字 PSO。深度無し・tonemap 後の LDR(B8G8R8A8)へプリマルチプライドアルファで合成する(MeshStats と同じブレンド式)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.MicroPolyStats", "VsMicroPolyStats");
		desc.pixelShader = shaders.GetBytecode("Passes.MicroPolyStats", "PsMicroPolyStats");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::One;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"MicroPolyStatsPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	MicroPolyStatsPass::~MicroPolyStatsPass()
	{
	}

	RGTextureHandle MicroPolyStatsPass::AddPass(RenderGraph& graph, const RGTextureHandle ldrColor, const MeshletStats& stats,
		const uint32_t width, const uint32_t height)
	{
		const MeshletStats::OverlayView view{ MeshletStats::CurrentOverlayView() };
		if (view == MeshletStats::OverlayView::Off || width == 0 || height == 0)
		{
			return ldrColor;
		}
		const MeshletStats::LatestValues& latest{ stats.Latest() };

		// 列: 主ビュー = Main(相 1)/ Post(相 2)/ Total、影 = カスケード 0〜3 / Total、影の 1 カスケード = その列だけ。
		shadergen::gMicroPolyStatsCB constants{};
		std::array<Column, kMaxSections> columns{};
		uint32_t validMask{ 0 };
		uint32_t count{ 0 };
		const auto addSlot = [&](const MeshletStats::Slot slot)
		{
			const uint32_t index{ static_cast<uint32_t>(slot) };
			if ((latest.validMask & (1u << index)) != 0)
			{
				columns[count] = ColumnFromSlot(latest.values[index]);
				validMask |= 1u << count;
			}
			++count;
		};
		if (view == MeshletStats::OverlayView::Main)
		{
			constants.viewKind = 0;
			addSlot(MeshletStats::Slot::MainPhase1);
			addSlot(MeshletStats::Slot::MainPhase2);
			constants.hiddenRows[0][1] = 0b11u; // Post の Instances / ClusterSlots = 相 1 のカウンタの写し(Main と同じ)なので出さない
			// 木のカウンタは相 2 で消さない(MeshletCullPass の MeshletHierarchyClear2)= Post の Leaves は相 1 + 相 2 の累計 → 相 2 の分にする。
			// NodeVisits(仕事の数)はノードの遮蔽(r.Meshlet.HierarchyCull.Occlusion != 0)のときだけ相 2 で 0 から数え直す。それ以外は累計 → 差にする。
			if (validMask == 0b11u)
			{
				const auto minus = [](const uint32_t a, const uint32_t b) { return a >= b ? a - b : 0u; };
				columns[1][3] = minus(columns[1][3], columns[0][3]);
				if (GCVarMeshletHierarchyCullOcclusion.Get() == 0)
				{
					columns[1][2] = minus(columns[1][2], columns[0][2]);
				}
			}
		}
		else if (view == MeshletStats::OverlayView::Shadow)
		{
			constants.viewKind = 1;
			for (uint32_t c{ 0 }; c < 4; ++c)
			{
				addSlot(static_cast<MeshletStats::Slot>(static_cast<uint32_t>(MeshletStats::Slot::Cascade0) + c));
			}
		}
		else
		{
			constants.viewKind = 2;
			constants.cascadeIndex = static_cast<uint32_t>(view) - static_cast<uint32_t>(MeshletStats::OverlayView::Cascade0);
			addSlot(static_cast<MeshletStats::Slot>(static_cast<uint32_t>(MeshletStats::Slot::Cascade0) + constants.cascadeIndex));
		}
		if (count > 1)
		{
			// 合計の列(足せる行 = ClustersSW / ClustersHW / Clusters / Tris / Verts だけを表示する)。値のある列だけ足す。
			Column total{};
			for (uint32_t c{ 0 }; c < count; ++c)
			{
				if ((validMask & (1u << c)) != 0)
				{
					for (uint32_t i{ 0 }; i < total.size(); ++i)
					{
						total[i] += columns[c][i];
					}
				}
			}
			columns[count] = total;
			validMask |= validMask != 0 ? (1u << count) : 0u;
			++count;
			constants.totalColumn = 1;
		}
		constants.sectionCount = count;
		constants.validMask = validMask;
		static_assert(sizeof(constants.values) == sizeof(uint32_t) * 12 * kMaxSections, "MicroPolyStats.slang の values と大きさを揃える");
		auto* values{ reinterpret_cast<uint32_t*>(&constants.values) };
		for (uint32_t c{ 0 }; c < count; ++c)
		{
			std::copy(columns[c].begin(), columns[c].end(), values + c * 12);
		}

		// 大きさ: 1080p 以上は 2 倍の文字。右上に置く(端から 1 文字ぶん空ける)。
		const uint32_t scale{ height >= 1000 && width >= 1600 ? 2u : 1u };
		const uint32_t charPixels{ kFontPixels * scale };
		const uint32_t columnsChars{ kLabelChars + 1 + count * kValueChars };
		const uint32_t tableWidth{ (std::min)(width, (columnsChars + 1) * charPixels) };
		const uint32_t tableHeight{ (std::min)(height, (kRows + 3) * charPixels) };
		constants.scale = scale;
		constants.size[0] = tableWidth;
		constants.size[1] = tableHeight;
		constants.origin[0] = width > tableWidth + charPixels ? width - tableWidth - charPixels : 0u;
		constants.origin[1] = charPixels * 4;

		struct MicroPolyStatsPassData
		{
			RGTextureHandle output{};
		};
		const MicroPolyStatsPassData& pass{ graph.AddRasterPass<MicroPolyStatsPassData>(
			u8"MicroPolyStats",
			[&](RasterPassBuilder& builder, MicroPolyStatsPassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline, constants](
				const RenderGraphRegistry&, const MicroPolyStatsPassData&, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形(表の外の画素はシェーダが捨てる)
			}) };
		return pass.output;
	}
}
