#include "RayTracingNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "RayTracingNode.h"
#include "SkyNode.h"

#include "../../RayTracing/ProbeBakePass.h"
#include <ZnCore/Strings/String.h>
#include <charconv>
#include <system_error>

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen
{
	static bool GProbeClearRequested{ false };
	static bool GVolumeBakeRequested{ false };
	static float GVolumeBakeSpacing{ 1.0f };
	static ConsoleCommand GCmdProbeVolumeBake{
		u8"gi.bakevolume",
		u8"適応プローブボリューム(ブリック方式)をレイトレースベイクし、空間変化する拡散 GI を適用する。"
		u8"ジオメトリ近傍ほど高密度。 gi.bakevolume [最小間隔m=1.0]",
		[](Span<const StringView> args)
		{
			float spacing{ 1.0f };
			if (!args.empty())
			{
				float parsed{ 0.0f };
				const char* first{ AsChar(args[0].data()) };
				const auto result{ std::from_chars(first, first + args[0].size(), parsed) };
				if (result.ec == std::errc{} && parsed > 0.05f)
				{
					spacing = parsed;
				}
			}
			GVolumeBakeSpacing = spacing;
			GVolumeBakeRequested = true;
		}
	};
	static ConsoleCommand GCmdProbeClear{
		u8"gi.clearprobe",
		u8"ベイク済みプローブボリュームを破棄して空 SH アンビエントへ戻す",
		[](Span<const StringView>) { GProbeClearRequested = true; }
	};

	void RayTracingNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeLighting, 40).Requires<LightInputsProduct>().Produces<ProbeBakeProduct>();
	}

	RayTracingNode::RayTracingNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_probeBakePass = std::make_unique<ProbeBakePass>(context.device, context.shaders, context.psoCache);
	}

	RayTracingNode::~RayTracingNode()
	{

	}

	void RayTracingNode::BuildGraph(RenderPipelineContext& ctx)
	{
		ctx.Write<ProbeBakeProduct>(ProbeBakeProduct::Type{ _probeBakePass.get() });
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		const DirectionalLightFeature* const directionalLights{ lightInputs.directionalLights };
		const SkyLightFeature* const skyLight{ lightInputs.skyLight };
		const bool skyLightReady{ lightInputs.skyLightReady };
		const uint32_t skyOnlyShSrv{ lightInputs.skyOnlyShSrv };

		// ---- レイトレースシーン(BLAS/TLAS)+ 適応プローブボリュームベイク(gi.bakevolume)。 ----
		// TLAS は毎フレーム再ビルド(標準形)。焼けた SH プールを拡散アンビエントへ供給する
		// (レイが可視性を運ぶので屋内で空の寄与が正しく消える。鏡面(prefilteredEnv)は従来のまま)。
		if (scene != nullptr && _device.SupportsRayTracing())
		{
			scene->GetRayTracingScene().Update(graph, scene->GetMeshFeature());

			if (GProbeClearRequested)
			{
				GProbeClearRequested = false;
				_probeBakePass->Clear();
			}
			if (GVolumeBakeRequested)
			{
				GVolumeBakeRequested = false;
				// ジオメトリ分布 = 各インスタンスのワールド AABB(メッシュのローカル AABB を transform で
				// 変換した 8 頂点の AABB)。AABB が重なるセルが高密度ブリック(L0)になる。
				std::vector<ProbeBakePass::GeometryBounds> geometryBounds;
				geometryBounds.reserve(scene->GetMeshFeature().Instances().size());
				for (const MeshInstance& instance : scene->GetMeshFeature().Instances())
				{
					if (instance.mesh == nullptr || !instance.mesh->IsValid())
					{
						continue;
					}
					const Vector3f localMin{ instance.mesh->BoundsMin() };
					const Vector3f localMax{ instance.mesh->BoundsMax() };
					float im[16];
					std::memcpy(im, &instance.transform, sizeof(im)); // 列優先 m[c*4+r]
					ProbeBakePass::GeometryBounds world{};
					bool first{ true };
					for (uint32_t corner{ 0 }; corner < 8; ++corner)
					{
						const float lx{ (corner & 1u) != 0 ? localMax.GetX() : localMin.GetX() };
						const float ly{ (corner & 2u) != 0 ? localMax.GetY() : localMin.GetY() };
						const float lz{ (corner & 4u) != 0 ? localMax.GetZ() : localMin.GetZ() };
						const float wx{ im[0] * lx + im[4] * ly + im[8] * lz + im[12] };
						const float wy{ im[1] * lx + im[5] * ly + im[9] * lz + im[13] };
						const float wz{ im[2] * lx + im[6] * ly + im[10] * lz + im[14] };
						if (first)
						{
							world.min = Vector3f{ wx, wy, wz };
							world.max = world.min;
							first = false;
						}
						else
						{
							world.min = Vector3f{ (std::min)(world.min.GetX(), wx),
								(std::min)(world.min.GetY(), wy), (std::min)(world.min.GetZ(), wz) };
							world.max = Vector3f{ (std::max)(world.max.GetX(), wx),
								(std::max)(world.max.GetY(), wy), (std::max)(world.max.GetZ(), wz) };
						}
					}
					geometryBounds.push_back(world);
				}
				_probeBakePass->RequestVolumeBake(
					Span<const ProbeBakePass::GeometryBounds>{ geometryBounds.data(), geometryBounds.size() },
					GVolumeBakeSpacing);
			}
			// 毎フレーム: インデックス格子/ブリックメタをトランジェントへ(ライティング/ベイク/デバッグ球が参照)。
			_probeBakePass->PrepareFrame();
			if (_probeBakePass->HasPendingVolumeWork())
			{
				// 太陽 = 先頭 DirectionalLight(無ければゼロ=空のみ)。
				Vector3f sunDirection{ 0.0f, 0.0f, 0.0f };
				Vector3f sunIlluminance{ 0.0f, 0.0f, 0.0f };
				GpuDirectionalLight sun{};
				if (directionalLights != nullptr && directionalLights->TryGetFirstLight(sun))
				{
					sunDirection = Vector3f{ -sun.direction[0], -sun.direction[1], -sun.direction[2] };
					sunIlluminance = Vector3f{
						sun.color[0] * sun.intensity, sun.color[1] * sun.intensity, sun.color[2] * sun.intensity };
				}
				// ミス時の空 = SkyLight のソースキューブ(プリフィルタ前の生の放射輝度)。フォールバック SH には
				// 現在のアンビエント(空 or 前回ボリューム)を渡す=繰り返しベイクで多バウンスへ収束。
				const uint32_t skyCubeSrv{ skyLightReady ? skyLight->SourceCubemapSrv() : rhi::InvalidBindlessIndex };
				const uint32_t fallbackShSrv{ skyOnlyShSrv };
				_probeBakePass->AddVolumePass(graph, scene->GetRayTracingScene(), skyCubeSrv, fallbackShSrv,
					sunDirection, sunIlluminance);
			}
		}
	}

}
