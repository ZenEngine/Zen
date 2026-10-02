#include "RayTracingNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "RayTracingNode.h"
#include "SkyNode.h"

#include "../../RayTracing/GiProbeVolume.h"
#include <ZnRenderer/Pipeline/RenderFrame.h>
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
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen
{
	void RayTracingNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// 入力成果は無い(scene 側の仕事は PrepareScene で済ませる)。BuildGraph は成果の公開だけ。
		builder.Phase(RenderPhase::BeforeLighting, 40).Produces<ProbeBakeProduct>();
	}

	RayTracingNode::RayTracingNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		// 状態は持たない(TLAS も焼いたボリュームもシーンのデータ = RenderScene 所有)。
	}

	RayTracingNode::~RayTracingNode()
	{

	}

	void RayTracingNode::BuildGraph(RenderFrame& ctx)
	{
		// view ごとの仕事は無い。焼いたボリュームを後段(ライティング/デバッグ球)へ公開するだけ。
		ctx.Write<ProbeBakeProduct>(ProbeBakeProduct::Type{
			ctx.scene != nullptr ? &ctx.scene->GetGiProbeVolume() : nullptr });
	}

	void RayTracingNode::PrepareScene(RenderScenePrepareContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ &ctx.scene };
		// ライト/スカイはシーンの feature から直接読む(LightInputs 成果は view の文脈にしか無いが、
		// ここで要るのは太陽と空キューブ = どちらも view 非依存)。
		const DirectionalLightFeature* const directionalLights{ &scene->GetDirectionalLightFeature() };
		const SkyLightFeature* const skyLight{ &scene->GetSkyLightFeature() };
		const bool skyLightReady{ GCVarSkyLight.Get() != 0 && skyLight->IsReadyForSampling() };
		const uint32_t skyOnlyShSrv{ skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex };

		// ---- レイトレースシーン(BLAS/TLAS)+ 適応プローブボリュームベイク(gi.bakevolume)。 ----
		// TLAS は毎フレーム再ビルド(標準形)。焼けた SH プールを拡散アンビエントへ供給する
		// (レイが可視性を運ぶので屋内で空の寄与が正しく消える。鏡面(prefilteredEnv)は従来のまま)。
		// どちらも scene の仕事なので**エンジンフレーム 1 回**(core が PrepareScene を 1 回に絞る)。
		if (_device.SupportsRayTracing())
		{
			GiProbeVolume& probeVolume{ scene->GetGiProbeVolume() };
			// スキンメッシュの BLAS refit はスキニング(CollectNode::PrepareScene が先に積む)より後に記録される。
			scene->GetRayTracingScene().Update(graph, scene->GetMeshFeature(), &scene->GetSkinningFeature());

			if (probeVolume.PollClearRequest())
			{
				probeVolume.Clear();
			}
			// ベイク要求はレベルのシーンだけが受ける(プレビュー/サムネイルは SetGiProbeBakeEnabled(false))。
			float bakeSpacing{ 1.0f };
			if (scene->GiProbeBakeEnabled() && probeVolume.PollBakeRequest(bakeSpacing))
			{
				// ジオメトリ分布 = 各インスタンスのワールド AABB(メッシュのローカル AABB を transform で
				// 変換した 8 頂点の AABB)。AABB が重なるセルが高密度ブリック(L0)になる。
				std::vector<GiProbeVolume::GeometryBounds> geometryBounds;
				geometryBounds.reserve(scene->GetMeshFeature().Instances().size());
				for (const MeshInstance& instance : scene->GetMeshFeature().Instances())
				{
					// **TLAS に載るインスタンスだけ**を範囲に入れる。レイが当たらないものを含めると、
					// 見えないジオメトリのために格子が広がる(海のスカートは 2000km 級の板なので、
					// 含めると格子が軸あたり上限で頭打ちになり、シーンの隅しか覆えなくなる)。
					if (!RayTracingScene::IsTraceableInstance(instance))
					{
						continue;
					}
					const Vector3f localMin{ instance.mesh->BoundsMin() };
					const Vector3f localMax{ instance.mesh->BoundsMax() };
					float im[16];
					std::memcpy(im, &instance.transform, sizeof(im)); // 列優先 m[c*4+r]
					GiProbeVolume::GeometryBounds world{};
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
				probeVolume.RequestVolumeBake(
					Span<const GiProbeVolume::GeometryBounds>{ geometryBounds.data(), geometryBounds.size() },
					bakeSpacing);
			}
			// 毎フレーム: インデックス格子/ブリックメタをトランジェントへ(ライティング/ベイク/デバッグ球が参照)。
			// トランジェントはフレーム寿命なので、同じフレームなら全 view が同じ SRV を読める。
			probeVolume.PrepareFrame();
			if (probeVolume.HasPendingVolumeWork())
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
				probeVolume.AddVolumePass(graph, scene->GetRayTracingScene(), scene->GetMaterialSystem().GraphRef(graph),
					skyCubeSrv, fallbackShSrv, sunDirection, sunIlluminance);
			}
		}
	}

}
