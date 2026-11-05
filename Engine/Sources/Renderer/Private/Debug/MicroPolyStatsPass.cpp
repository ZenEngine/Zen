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
		constexpr uint32_t kRows{ 14 };       // MicroPolyStats.slang の kMicroPolyRows
		constexpr uint32_t kLabelChars{ 12 }; // 同 kLabelChars
		constexpr uint32_t kValueChars{ 11 }; // 同 kValueChars
		constexpr uint32_t kFontPixels{ 8 };  // S2H の文字の大きさ

		// 1 列ぶんの 16 値(表の行の順。後ろ 2 つは未使用)。MeshletStats の 1 スロットの値から作る。
		using Column = std::array<uint32_t, 16>;
		// 行(MicroPolyStats.slang の PrintRowLabel と同じ順)。
		enum Row : uint32_t
		{
			kRowInstances = 0, kRowInstVisible, kRowClusterSlots, kRowNodeVisits, kRowNodeTests, kRowCandidates, kRowLeafVisits,
			kRowClustersSw, kRowClustersHw, kRowClusters, kRowTris, kRowVerts, kRowMasked, kRowRootClusters,
		};

		Column ColumnFromSlot(const std::array<uint32_t, MeshletStats::kValuesPerSlot>& v)
		{
			// [6] 視錐台を通ったインスタンス(遮蔽は見ない)[29] 相 1 で根が残ったインスタンス [7] クラスタの枠の合計 [31] 訪ねたノード(葉を含む)[28] 判定したノード
			// [9] 判定したクラスタ(Candidates)[8] 訪ねた葉 [2] SW クラスタ [0] クラスタ [1] 三角形 [27] 頂点 [4] Masked [10] 根のクラスタ
			// NodeVisits の行 = [31] − [8] = 葉を除いた内部ノード(根を含む)、葉は LeafVisits の行。UE の NaniteStats の NodeVisits は葉を数えない
			// (出力の観察で確かめた。MeshletCookQuality.md §80.3)ので同じ数え方にする。
			const uint32_t clusters{ v[0] };
			const uint32_t sw{ v[2] };
			const uint32_t leafVisits{ v[8] };
			const uint32_t nodeVisits{ v[31] >= leafVisits ? v[31] - leafVisits : 0u };
			return Column{ v[6], v[29], v[7], nodeVisits, v[28], v[9], leafVisits, sw, clusters >= sw ? clusters - sw : 0u, clusters, v[1], v[27], v[4], v[10], 0u, 0u };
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
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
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
			constants.hiddenRows[0][1] = (1u << kRowInstances) | (1u << kRowClusterSlots); // Post の Instances / ClusterSlots = 相 1 の写し(Main と同じ)
			// 木のカウンタは相 2 で消さない(MeshletCullPass の MeshletHierarchyClear2)= 相 2 の後の値は相 1 + 相 2 の累計 → Post は相 2 の分にする。
			// Candidates(仕事の数)はノードの遮蔽(r.Meshlet.HierarchyCull.Occlusion != 0)のときだけ相 2 で 0 から数え直す。それ以外は累計 → 差にする。
			// InstVisible の Post = 相 2 で見えた根([30]。相 1 では 0 = 相 2 の分そのもの)。
			if (validMask == 0b11u)
			{
				const auto minus = [](const uint32_t a, const uint32_t b) { return a >= b ? a - b : 0u; };
				const auto& phase2{ latest.values[static_cast<uint32_t>(MeshletStats::Slot::MainPhase2)] };
				columns[1][kRowInstVisible] = phase2[30];
				columns[1][kRowNodeVisits] = minus(columns[1][kRowNodeVisits], columns[0][kRowNodeVisits]);
				columns[1][kRowNodeTests] = minus(columns[1][kRowNodeTests], columns[0][kRowNodeTests]);
				columns[1][kRowLeafVisits] = minus(columns[1][kRowLeafVisits], columns[0][kRowLeafVisits]);
				if (GCVarMeshletHierarchyCullOcclusion.Get() == 0)
				{
					columns[1][kRowCandidates] = minus(columns[1][kRowCandidates], columns[0][kRowCandidates]);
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
		static_assert(sizeof(constants.values) == sizeof(uint32_t) * 16 * kMaxSections, "MicroPolyStats.slang の values と大きさを揃える");
		auto* values{ reinterpret_cast<uint32_t*>(&constants.values) };
		for (uint32_t c{ 0 }; c < count; ++c)
		{
			std::copy(columns[c].begin(), columns[c].end(), values + c * 16);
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
			[device = &_device, pipeline = _pipeline.For(graph.GetTextureDesc(ldrColor).format), constants](
				const RenderGraphRegistry&, const MicroPolyStatsPassData&, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形(表の外の画素はシェーダが捨てる)
			}) };
		return pass.output;
	}
}
