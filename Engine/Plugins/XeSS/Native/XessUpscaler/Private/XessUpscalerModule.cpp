#include <ZnXessUpscaler/XessUpscaler.h>
#include "XessTemporalUpscaler.h"
#include "XessUpscalerSettings.h"

#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/Upscale/TemporalUpscaler.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Modules/ModuleManager.h>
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
		// r.XeSS の切替で r.AA(Renderer 側の CVar。名前経由で触る)を External(3)⇄TAA(1) に合わせる。
		// External = 標準 TAA は走らず velocity は集まり、ジッタは XeSS が決める(r.AA の意味は PipelineCommon.h)。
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

		// パイプラインごとの生成関数。r.XeSS が無効なら積まない(null = 標準 TAA が走る)。
		// r.XeSS の切替は NotifyTemporalUpscalerChanged で既存パイプラインへ伝わる(次の取得時に実体を作り直す)。
		std::unique_ptr<ITemporalUpscaler> MakeUpscaler(const RenderPipelineBuildContext& context)
		{
			if (GCVarXess.Get() == 0)
			{
				return nullptr;
			}
			return std::make_unique<XessTemporalUpscaler>(context);
		}

		[[nodiscard]] const XessTemporalUpscaler* FindXess(const RenderPipeline& pipeline) noexcept
		{
			const ITemporalUpscaler* const upscaler{ pipeline.TemporalUpscaler() };
			// 名前は実体の種類ごとの文字列リテラル(同じモジュールの定数 = ポインタ比較で足りる)。
			return upscaler != nullptr && upscaler->Name() == XessTemporalUpscaler::kName
				? static_cast<const XessTemporalUpscaler*>(upscaler) : nullptr;
		}

		bool g_registered{ false };
	}

	CVarInt GCVarXess(u8"r.XeSS", 0, u8"Intel XeSS 超解像: 0=Off(既定) 1=On(標準 TAA の代わりに XeSS が走り、r.AA を 3=External にする)");
	CVarInt GCVarXessQuality(u8"r.XeSS.Quality", 4,
		u8"XeSS の品質段階(内部解像度比を決める): 0=NativeAA(1.0x) 1=UltraQuality+(1.3x) 2=UltraQuality(1.5x) 3=Quality(1.7x) "
		u8"4=Balanced(2.0x・既定) 5=Performance(2.3x) 6=UltraPerformance(3.0x) -1=r.RenderScale に従う");

	bool RegisterXessUpscaler()
	{
		if (g_registered)
		{
			return IsXessSdkAvailable();
		}
		if (!RegisterTemporalUpscaler(&MakeUpscaler))
		{
			return false; // 別の外部アップスケーラが登録済み(ログ済み)
		}
		// CVar の変化 = 生成関数の判断材料が変わった → 世代を進めて既存パイプラインの実体を作り直させる。
		GCVarXess.SetOnChanged([](const CVarInt& cvar)
		{
			SyncAaModeWithXess(cvar.Get() != 0);
			NotifyTemporalUpscalerChanged();
		});
		g_registered = true;
		if (GCVarXess.Get() != 0)
		{
			SyncAaModeWithXess(true); // 設定ファイル/コマンドラインで既に On なら整合させる
		}
		ZEN_LOG(LogXessUpscalerModule, Info, u8"[XeSS] プラグインを登録しました(有効化は r.XeSS 1)");
		return IsXessSdkAvailable();
	}

	void UnregisterXessUpscaler()
	{
		if (!g_registered)
		{
			return;
		}
		GCVarXess.SetOnChanged({});
		UnregisterTemporalUpscaler(&MakeUpscaler);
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
		const XessTemporalUpscaler* const xess{ FindXess(pipeline) };
		return xess != nullptr && xess->ExecutedLastBuild();
	}

	bool DidXessResetHistoryLastRender(const RenderPipeline& pipeline) noexcept
	{
		const XessTemporalUpscaler* const xess{ FindXess(pipeline) };
		return xess != nullptr && xess->ResetHistoryLastBuild();
	}

	/** モジュール本体: Startup で登録・Shutdown で解除(unload 前に RenderSystem::RefreshTemporalUpscalers で実体を外すこと)。 */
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
