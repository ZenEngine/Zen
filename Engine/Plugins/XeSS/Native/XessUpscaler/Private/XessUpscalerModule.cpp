#include <ZnXessUpscaler/XessUpscaler.h>
#include "XessUpscalerNode.h"
#include "XessUpscalerSettings.h"

#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineRecipe.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <memory>

#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
	ZEN_THIRD_PARTY_INCLUDES_START
	#include <xess/xess.h>
	ZEN_THIRD_PARTY_INCLUDES_END
#endif

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogXessUpscalerModule, Info, All);

	namespace
	{
		constexpr const char8_t* kRecipeCustomizerId{ u8"XeSS.Upscaler.Recipe" };

		// r.XeSS の切替で r.AA(Renderer 側の CVar。名前経由で触る)を External(3)⇄TAA(1) に合わせる。
		// External = 標準 TAA は走らず velocity は集まり、ジッタは XeSS ノードが決める(r.AA の意味は PipelineCommon.h)。
		void SyncAaModeWithXess(const bool xessOn)
		{
			ICVar* const aa{ ConsoleRegistry::Get().FindCVar(u8"r.AA") };
			if (aa == nullptr || aa->GetType() != CVarType::Int)
			{
				return;
			}
			CVarInt& aaMode{ static_cast<CVarInt&>(*aa) };
			constexpr int32_t kTaa{ 1 };
			constexpr int32_t kExternal{ 3 };
			if (xessOn && aaMode.Get() != kExternal)
			{
				aaMode.Set(kExternal, CVarSetBy::Console);
			}
			else if (!xessOn && aaMode.Get() == kExternal)
			{
				aaMode.Set(kTaa, CVarSetBy::Console);
			}
		}

		// 標準 Recipe への介入: r.XeSS 有効なら Taa を外し、XeSS.Upscaler を Upscale(フォールバックのリサンプル)の直前へ挿す
		// (ITemporalJitterProvider の provider は 1 つ = Taa と同居できない)。無効なら標準のまま。
		void CustomizeRecipe(RenderPipelineRecipe& recipe, const RenderPipelineDesc&)
		{
			if (GCVarXess.Get() == 0)
			{
				return;
			}
			recipe.Disable(u8"Taa");
			recipe.InsertBefore(u8"Upscale", kXessUpscalerNodeId);
		}

		std::unique_ptr<IRenderPipelineNode> MakeNode(const RenderPipelineBuildContext& context)
		{
			return std::make_unique<XessUpscalerNode>(context);
		}

		bool g_registered{ false };
	}

	CVarInt GCVarXess(u8"r.XeSS", 0, u8"Intel XeSS 超解像: 0=Off(既定) 1=On(標準 Recipe の Taa を XeSS.Upscaler に差し替え、r.AA を 3=External にする)");
	CVarInt GCVarXessQuality(u8"r.XeSS.Quality", 4,
		u8"XeSS の品質段階(内部解像度比を決める): 0=NativeAA(1.0x) 1=UltraQuality+(1.3x) 2=UltraQuality(1.5x) 3=Quality(1.7x) "
		u8"4=Balanced(2.0x・既定) 5=Performance(2.3x) 6=UltraPerformance(3.0x) -1=r.RenderScale に従う");

	bool RegisterXessUpscaler()
	{
		if (g_registered)
		{
			return IsXessSdkAvailable();
		}
		RenderPipelineNodeRegistry& registry{ RenderPipelineNodeRegistry::Get() };
		(void)registry.Register(kXessUpscalerNodeId, &MakeNode, &XessUpscalerNode::Describe);
		registry.AddRecipeCustomizer(kRecipeCustomizerId, &CustomizeRecipe);
		// CVar の変化 = 標準 Recipe の判断材料が変わった → 世代を進めて既存パイプラインを作り直させる。
		GCVarXess.SetOnChanged([](const CVarInt& cvar)
		{
			SyncAaModeWithXess(cvar.Get() != 0);
			RenderPipelineNodeRegistry::Get().NotifyRecipeInputsChanged();
		});
		g_registered = true;
		if (GCVarXess.Get() != 0)
		{
			SyncAaModeWithXess(true); // 設定ファイル/コマンドラインで既に On なら整合させる
		}
		ZEN_LOG(LogXessUpscalerModule, Info, u8"[XeSS] プラグインを登録しました(ノード '{Node}'。有効化は r.XeSS 1)", kXessUpscalerNodeId);
		return IsXessSdkAvailable();
	}

	void UnregisterXessUpscaler()
	{
		if (!g_registered)
		{
			return;
		}
		GCVarXess.SetOnChanged({});
		RenderPipelineNodeRegistry& registry{ RenderPipelineNodeRegistry::Get() };
		registry.RemoveRecipeCustomizer(kRecipeCustomizerId);
		registry.Unregister(kXessUpscalerNodeId);
		g_registered = false;
	}

	bool IsXessSdkAvailable() noexcept
	{
#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
		return true;
#else
		return false;
#endif
	}

	bool QueryXessSdkVersion(XessSdkVersion& outVersion) noexcept
	{
#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
		xess_version_t version{};
		if (xessGetVersion(&version) != XESS_RESULT_SUCCESS)
		{
			return false;
		}
		outVersion.major = version.major;
		outVersion.minor = version.minor;
		outVersion.patch = version.patch;
		return true;
#else
		outVersion = XessSdkVersion{};
		return false;
#endif
	}

	bool DidXessUpscaleLastRender(const RenderPipeline& pipeline) noexcept
	{
		const IRenderPipelineNode* const node{ pipeline.FindNode(StringId{ kXessUpscalerNodeId }) };
		if (node == nullptr || node->TypeKey() != HashReflectedName(kXessUpscalerNodeId))
		{
			return false;
		}
		return static_cast<const XessUpscalerNode*>(node)->ExecutedLastBuild();
	}

	bool DidXessResetHistoryLastRender(const RenderPipeline& pipeline) noexcept
	{
		const IRenderPipelineNode* const node{ pipeline.FindNode(StringId{ kXessUpscalerNodeId }) };
		if (node == nullptr || node->TypeKey() != HashReflectedName(kXessUpscalerNodeId))
		{
			return false;
		}
		return static_cast<const XessUpscalerNode*>(node)->ResetHistoryLastBuild();
	}

	/** モジュール本体: Startup で登録・Shutdown で解除(unload 前に RenderSystem::RebuildStalePipelines を済ませること)。 */
	class XessUpscalerModule final : public IModule
	{
	public:
		void StartupModule() override
		{
			(void)RegisterXessUpscaler();
		}
		void ShutdownModule() override
		{
			UnregisterXessUpscaler();
		}
	};
}

ZEN_IMPLEMENT_MODULE(zen::XessUpscalerModule, XessUpscaler)
