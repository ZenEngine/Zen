#include "EngineViewPresentation.h"
#include "EngineLoopLog.h"
#include "EngineConsole.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		// screen.fadeout / screen.fadein — 画面フェード(暗転 / 暗転明け)。開発・検証用(ゲームは C# Screen から)。
		zen::ConsoleCommand g_cmdScreenFadeOut{
			u8"screen.fadeout",
			u8"画面を黒へフェードする。 screen.fadeout [秒=0.5]",
			[](Span<const StringView> args)
			{
				if (ConsoleTargets().viewPresentation == nullptr)
				{
					return;
				}
				ConsoleTargets().viewPresentation->GetScreenFade(0)->FadeOut(args.empty() ? 0.5f : ParseFloatOr(args[0], 0.5f));
			}
		};
		zen::ConsoleCommand g_cmdScreenFadeIn{
			u8"screen.fadein",
			u8"黒から戻す。 screen.fadein [秒=0.5] [テクスチャを待つ 0|1 = 1] [待ちの上限秒 = 3]"
			u8"(待つ = 今の見え方のテクスチャが揃う・失敗・時間切れのどれかまで黒を保つ。待ち続けない)",
			[](Span<const StringView> args)
			{
				if (ConsoleTargets().viewPresentation == nullptr)
				{
					return;
				}
				const float seconds{ args.size() >= 1 ? ParseFloatOr(args[0], 0.5f) : 0.5f };
				const bool wait{ args.size() >= 2 ? ParseFloatOr(args[1], 1.0f) != 0.0f : true };
				const float maxWait{ args.size() >= 3 ? ParseFloatOr(args[2], 3.0f) : 3.0f };
				ConsoleTargets().viewPresentation->SetFadeMaxWaitSeconds(maxWait);
				ConsoleTargets().viewPresentation->GetScreenFade(0)->FadeIn(seconds, wait, maxWait);
			}
		};
	}

	EngineViewPresentation::EngineViewPresentation(RenderSystem& renderSystem, ViewportContextRegistry& viewports, const ViewportId mainViewport)
		: _renderSystem{ renderSystem }, _viewports{ viewports }, _mainViewport{ mainViewport }
	{
	}

	ScreenFade* EngineViewPresentation::GetScreenFade(const int32_t view)
	{
		return view == 0 ? &_fade : nullptr;
	}

	uint32_t EngineViewPresentation::PrefetchCamera(const int32_t view, const CameraState& camera, const float maxWaitSeconds)
	{
		ViewportContext* const context{ view == 0 ? _viewports.get(_mainViewport) : nullptr };
		if (context == nullptr || context->Scene() == nullptr)
		{
			return 0;
		}
		const uint32_t width{ context->GetViewport().Width() };
		const uint32_t height{ context->GetViewport().Height() };
		if (width == 0 || height == 0)
		{
			return 0;
		}
		RenderView renderView{ BuildRenderView(camera, width, height) };
		renderView.SetOutputDimensions(width, height);
		// 上限は描画フレーム数で持つ(ゲートは描画フレームごとに進む)。60 Hz 換算・最低 1 フレーム。
		const uint32_t maxFrames{ (std::max)(1u, static_cast<uint32_t>(std::ceil((std::max)(maxWaitSeconds, 0.0f) * 60.0f))) };
		return _renderSystem.PrefetchView(renderView, context->Scene()->GetMeshFeature(), maxFrames);
	}

	ViewPrefetchStatus EngineViewPresentation::GetPrefetchStatus(const uint32_t ticket) const
	{
		return static_cast<ViewPrefetchStatus>(_renderSystem.GetViewPrefetchState(ticket));
	}

	void EngineViewPresentation::CancelPrefetch(const uint32_t ticket)
	{
		_renderSystem.CancelViewPrefetch(ticket);
	}

	void EngineViewPresentation::Update(const float deltaSeconds)
	{
		ViewportContext* const context{ _viewports.get(_mainViewport) };
		if (_fade.TakeTextureWaitRequest())
		{
			// 暗転明けの見え方(今のカメラ)を先読みする。出せなければ(カメラ・シーン無し)待たない。
			_fadeTicket = context != nullptr && context->Camera() != nullptr
				? PrefetchCamera(0, *context->Camera(), _fadeMaxWaitSeconds) : 0u;
			ZEN_LOG(LogEngineLoop, Info, u8"[screen] 暗転明けの見え方を先読み(チケット {Ticket})", _fadeTicket);
		}
		const ViewPrefetchStatus status{ _fadeTicket != 0 ? GetPrefetchStatus(_fadeTicket) : ViewPrefetchStatus::Unknown };
		const bool settled{ status != ViewPrefetchStatus::Waiting };
		const ScreenFade::Phase before{ _fade.GetPhase() };
		_fade.Advance(deltaSeconds, settled);
		if (before == ScreenFade::Phase::WaitingForTextures && _fade.GetPhase() != ScreenFade::Phase::WaitingForTextures)
		{
			ZEN_LOG(LogEngineLoop, Info, u8"[screen] 暗転明け: テクスチャ待ちを終えました(先読み {Status}。0=無/1=待/2=揃/3=失敗混在/4=時間切れ/5=打切)",
				static_cast<uint32_t>(status));
			_fadeTicket = 0;
		}
		if (context != nullptr)
		{
			context->Settings().screenFade = _fade.Alpha();
		}
	}
}
