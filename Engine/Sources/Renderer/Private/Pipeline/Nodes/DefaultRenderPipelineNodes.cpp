#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include "CollectNode.h"
#include "WireframeNode.h"
#include "GBufferNode.h"
#include "DecalNode.h"
#include "EffectNode.h"
#include "ShadowNode.h"
#include "CloudShadowNode.h"
#include "EnvironmentNode.h"
#include "SsaoNode.h"
#include "SsrNode.h"
#include "PickingNode.h"
#include "LightInputsNode.h"
#include "RayTracingNode.h"
#include "ReflectionsNode.h"
#include "LightingNode.h"
#include "SubsurfaceNode.h"
#include "PathTracerNode.h"
#include "SkyNode.h"
#include "VolumetricFogNode.h"
#include "VelocityNode.h"
#include "WaterNode.h"
#include "HairNode.h"
#include "HairShadowNode.h"
#include "TranslucentNode.h"
#include "DebugSpheresNode.h"
#include "TaaNode.h"
#include "PostProcessNode.h"
#include "ExposureNode.h"
#include "LocalExposureNode.h"
#include "UpscaleNode.h"
#include "DebugViewNode.h"
#include "TonemapNode.h"
#include "FxaaNode.h"
#include "SceneOverlayNode.h"
#include "EditorHudNode.h"

namespace zen
{
	void RegisterDefaultRenderPipelineNodes()
	{
		// 標準 30 ノード + Effect + LocalExposure(語彙)。採用構成は DefaultRenderPipelineRecipe。未登録の id だけ登録する(プラグインの同 id 差し替えを上書きしない)。
		// sealed = 他の標準ノードが具象型(FindNode<T>)で結合しているノード。差し替えると内部結合が壊れるので登録簿が拒否する。
		// 差し替え可能にしたいものは能力(RenderPipelineCapabilities.h)/ 成果へ昇格させてから sealed を外す。
		// 公開の差し替え点(Tonemap / Upscale / Taa / Ssr / Picking / EditorHud)は RenderPipeline.md §2-1-b。
		constexpr bool kSealed{ true };
		RenderPipelineNodeRegistry& registry{ RenderPipelineNodeRegistry::Get() };
		registry.RegisterIfAbsent<CollectNode>();
		registry.RegisterIfAbsent<WireframeNode>();
		registry.RegisterIfAbsent<GBufferNode>(kSealed);
		registry.RegisterIfAbsent<DecalNode>();
		registry.RegisterIfAbsent<EffectNode>();
		registry.RegisterIfAbsent<ShadowNode>(kSealed);
		registry.RegisterIfAbsent<CloudShadowNode>();
		registry.RegisterIfAbsent<EnvironmentNode>();
		registry.RegisterIfAbsent<SsaoNode>();
		registry.RegisterIfAbsent<SsrNode>(kSealed);
		registry.RegisterIfAbsent<PickingNode>(kSealed);
		registry.RegisterIfAbsent<LightInputsNode>();
		registry.RegisterIfAbsent<RayTracingNode>(kSealed);
		registry.RegisterIfAbsent<ReflectionsNode>(kSealed);
		registry.RegisterIfAbsent<LightingNode>(kSealed);
		registry.RegisterIfAbsent<SubsurfaceNode>(kSealed);
		registry.RegisterIfAbsent<PathTracerNode>(kSealed);
		registry.RegisterIfAbsent<SkyNode>(kSealed);
		registry.RegisterIfAbsent<VolumetricFogNode>();
		registry.RegisterIfAbsent<VelocityNode>(kSealed);
		registry.RegisterIfAbsent<HairNode>();
		registry.RegisterIfAbsent<HairShadowNode>();
		registry.RegisterIfAbsent<WaterNode>();
		registry.RegisterIfAbsent<TranslucentNode>();
		registry.RegisterIfAbsent<DebugSpheresNode>();
		registry.RegisterIfAbsent<TaaNode>();
		registry.RegisterIfAbsent<PostProcessNode>();
		registry.RegisterIfAbsent<ExposureNode>();
		registry.RegisterIfAbsent<LocalExposureNode>();
		registry.RegisterIfAbsent<UpscaleNode>();
		registry.RegisterIfAbsent<DebugViewNode>();
		registry.RegisterIfAbsent<TonemapNode>();
		registry.RegisterIfAbsent<FxaaNode>();
		registry.RegisterIfAbsent<SceneOverlayNode>();
		registry.RegisterIfAbsent<EditorHudNode>();
	}
}
