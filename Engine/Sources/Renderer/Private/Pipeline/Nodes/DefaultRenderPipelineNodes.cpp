#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include "CollectNode.h"
#include "WireframeNode.h"
#include "GBufferNode.h"
#include "DecalNode.h"
#include "ShadowNode.h"
#include "CloudShadowNode.h"
#include "EnvironmentNode.h"
#include "SsaoNode.h"
#include "SsrNode.h"
#include "PickingNode.h"
#include "LightInputsNode.h"
#include "RayTracingNode.h"
#include "LightingNode.h"
#include "SubsurfaceNode.h"
#include "PathTracerNode.h"
#include "SkyNode.h"
#include "VolumetricFogNode.h"
#include "VelocityNode.h"
#include "WaterNode.h"
#include "TranslucentNode.h"
#include "DebugSpheresNode.h"
#include "TaaNode.h"
#include "PostProcessNode.h"
#include "DebugViewNode.h"
#include "UpscaleNode.h"
#include "ExposureNode.h"
#include "TonemapNode.h"
#include "SceneOverlayNode.h"
#include "EditorHudNode.h"

#include <cstring>

namespace zen
{
	namespace
	{
		template<class T>
		std::unique_ptr<IRenderPipelineNode> Make(const RenderPipelineBuildContext& context)
		{
			return std::make_unique<T>(context);
		}
	}

	void RegisterDefaultRenderPipelineNodes()
	{
		// sealed = 他の標準ノードが具象型(FindNode<T>)で結合しているノード。差し替えると内部結合が壊れるので登録簿が拒否する。
		// 差し替え可能にしたいものは能力(RenderPipelineCapabilities.h)へ昇格させてから sealed を外す。
		struct Sealed final
		{
			[[nodiscard]] bool contains(const char8_t* id) const noexcept
			{
				for (const char8_t* sealed : { GBufferNode::kNodeId, ShadowNode::kNodeId, SkyNode::kNodeId, PickingNode::kNodeId,
					SsrNode::kNodeId, RayTracingNode::kNodeId, LightingNode::kNodeId, SubsurfaceNode::kNodeId,
					PathTracerNode::kNodeId, VelocityNode::kNodeId })
				{
					if (std::strcmp(reinterpret_cast<const char*>(sealed), reinterpret_cast<const char*>(id)) == 0)
					{
						return true;
					}
				}
				return false;
			}
		};
		const Sealed kSealed{};

		// 標準 29 ノード(語彙)。採用構成は DefaultRenderPipelineRecipe。未登録の id だけ登録する(プラグインの同 id 差し替えを上書きしない)。
		RenderPipelineNodeRegistry& registry{ RenderPipelineNodeRegistry::Get() };
		registry.RegisterIfAbsent(CollectNode::kNodeId, &Make<CollectNode>, &CollectNode::Describe, kSealed.contains(CollectNode::kNodeId));
		registry.RegisterIfAbsent(WireframeNode::kNodeId, &Make<WireframeNode>, &WireframeNode::Describe, kSealed.contains(WireframeNode::kNodeId));
		registry.RegisterIfAbsent(GBufferNode::kNodeId, &Make<GBufferNode>, &GBufferNode::Describe, kSealed.contains(GBufferNode::kNodeId));
		registry.RegisterIfAbsent(DecalNode::kNodeId, &Make<DecalNode>, &DecalNode::Describe, kSealed.contains(DecalNode::kNodeId));
		registry.RegisterIfAbsent(ShadowNode::kNodeId, &Make<ShadowNode>, &ShadowNode::Describe, kSealed.contains(ShadowNode::kNodeId));
		registry.RegisterIfAbsent(CloudShadowNode::kNodeId, &Make<CloudShadowNode>, &CloudShadowNode::Describe, kSealed.contains(CloudShadowNode::kNodeId));
		registry.RegisterIfAbsent(EnvironmentNode::kNodeId, &Make<EnvironmentNode>, &EnvironmentNode::Describe, kSealed.contains(EnvironmentNode::kNodeId));
		registry.RegisterIfAbsent(SsaoNode::kNodeId, &Make<SsaoNode>, &SsaoNode::Describe, kSealed.contains(SsaoNode::kNodeId));
		registry.RegisterIfAbsent(SsrNode::kNodeId, &Make<SsrNode>, &SsrNode::Describe, kSealed.contains(SsrNode::kNodeId));
		registry.RegisterIfAbsent(PickingNode::kNodeId, &Make<PickingNode>, &PickingNode::Describe, kSealed.contains(PickingNode::kNodeId));
		registry.RegisterIfAbsent(LightInputsNode::kNodeId, &Make<LightInputsNode>, &LightInputsNode::Describe, kSealed.contains(LightInputsNode::kNodeId));
		registry.RegisterIfAbsent(RayTracingNode::kNodeId, &Make<RayTracingNode>, &RayTracingNode::Describe, kSealed.contains(RayTracingNode::kNodeId));
		registry.RegisterIfAbsent(LightingNode::kNodeId, &Make<LightingNode>, &LightingNode::Describe, kSealed.contains(LightingNode::kNodeId));
		registry.RegisterIfAbsent(SubsurfaceNode::kNodeId, &Make<SubsurfaceNode>, &SubsurfaceNode::Describe, kSealed.contains(SubsurfaceNode::kNodeId));
		registry.RegisterIfAbsent(PathTracerNode::kNodeId, &Make<PathTracerNode>, &PathTracerNode::Describe, kSealed.contains(PathTracerNode::kNodeId));
		registry.RegisterIfAbsent(SkyNode::kNodeId, &Make<SkyNode>, &SkyNode::Describe, kSealed.contains(SkyNode::kNodeId));
		registry.RegisterIfAbsent(VolumetricFogNode::kNodeId, &Make<VolumetricFogNode>, &VolumetricFogNode::Describe, kSealed.contains(VolumetricFogNode::kNodeId));
		registry.RegisterIfAbsent(VelocityNode::kNodeId, &Make<VelocityNode>, &VelocityNode::Describe, kSealed.contains(VelocityNode::kNodeId));
		registry.RegisterIfAbsent(WaterNode::kNodeId, &Make<WaterNode>, &WaterNode::Describe, kSealed.contains(WaterNode::kNodeId));
		registry.RegisterIfAbsent(TranslucentNode::kNodeId, &Make<TranslucentNode>, &TranslucentNode::Describe, kSealed.contains(TranslucentNode::kNodeId));
		registry.RegisterIfAbsent(DebugSpheresNode::kNodeId, &Make<DebugSpheresNode>, &DebugSpheresNode::Describe, kSealed.contains(DebugSpheresNode::kNodeId));
		registry.RegisterIfAbsent(TaaNode::kNodeId, &Make<TaaNode>, &TaaNode::Describe, kSealed.contains(TaaNode::kNodeId));
		registry.RegisterIfAbsent(PostProcessNode::kNodeId, &Make<PostProcessNode>, &PostProcessNode::Describe, kSealed.contains(PostProcessNode::kNodeId));
		registry.RegisterIfAbsent(DebugViewNode::kNodeId, &Make<DebugViewNode>, &DebugViewNode::Describe, kSealed.contains(DebugViewNode::kNodeId));
		registry.RegisterIfAbsent(UpscaleNode::kNodeId, &Make<UpscaleNode>, &UpscaleNode::Describe, kSealed.contains(UpscaleNode::kNodeId));
		registry.RegisterIfAbsent(ExposureNode::kNodeId, &Make<ExposureNode>, &ExposureNode::Describe, kSealed.contains(ExposureNode::kNodeId));
		registry.RegisterIfAbsent(TonemapNode::kNodeId, &Make<TonemapNode>, &TonemapNode::Describe, kSealed.contains(TonemapNode::kNodeId));
		registry.RegisterIfAbsent(SceneOverlayNode::kNodeId, &Make<SceneOverlayNode>, &SceneOverlayNode::Describe, kSealed.contains(SceneOverlayNode::kNodeId));
		registry.RegisterIfAbsent(EditorHudNode::kNodeId, &Make<EditorHudNode>, &EditorHudNode::Describe, kSealed.contains(EditorHudNode::kNodeId));

	}
}
