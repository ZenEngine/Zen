#include <ZnEntry/EngineLoop.h>
#include "EngineLoopLog.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <cstdlib>
#include <optional>

namespace zen
{
	void EngineLoop::ReadAutomationOptions()
	{
		// 自動化オプション(CI/自動チューニング):
		//   --screenshot-frame=N [--screenshot-name=X] : N フレーム目に TakeScreenShot を発行
		//   --exit-frame=M                             : M フレーム目で終了
		const auto parseFrameOption = [](const char8_t* name) -> uint64_t
		{
			if (const std::optional<StringView> value{ CommandLine::Get().GetOptionValue(name) })
			{
				const String text{ *value };
				return std::strtoull(reinterpret_cast<const char*>(text.GetData()), nullptr, 10);
			}
			return 0;
		};
		_screenshotFrame = parseFrameOption(u8"screenshot-frame");
		_exitFrame = parseFrameOption(u8"exit-frame");
		//   --screenshot-settle-frames=K [--screenshot-max-wait=F]: N フレーム以降、読み込み中のリソース・表示待ちのテクスチャ・
		//   mip の読み込み/追い出しが K フレーム続けて 0 になってから撮る(自動検証の撮影を収束後にする)。F フレーム(既定 1800)
		//   待っても落ち着かなければ撮らずにエラーを出して終える(撮影が無い = 呼び出し側が失敗にできる)。
		_screenshotSettleFrames = static_cast<uint32_t>(parseFrameOption(u8"screenshot-settle-frames"));
		if (const uint64_t maxWait{ parseFrameOption(u8"screenshot-max-wait") }; maxWait != 0)
		{
			_screenshotMaxWaitFrames = static_cast<uint32_t>(maxWait);
		}
		// ピック診断: --pick-frame=N でフレーム N に画面中央へピック要求を注入する(CI/切り分け用。
		// 入力経路を迂回して RenderPipeline へ直接要求する=GPU チェーン+readback+サブシステム消費の検証)。
		_pickFrame = parseFrameOption(u8"pick-frame");

		if (const std::optional<StringView> name{ CommandLine::Get().GetOptionValue(u8"screenshot-name") })
		{
			_screenshotName = String{ *name };
		}
	}

	void EngineLoop::RunExecAtCommands()
	{
		// 自動化: --exec-at=<frame>:<line;line…>(複数指定可)。指定フレームの先頭でコンソール行を実行する
		// (CI/スモーク/エージェントの runtime.run 用。1 フレーム目の初期化も、状態が出来上がった後の操作も同じ形)。
		// 実行結果(「不明なコマンド/変数: …」を含む)は必ずログへ出す — 捨てると失敗が無音になり、
		// 存在しないコマンドを投げても分からない(2026-09-27 に実際に踏んだ)。
		{
			const CommandLine& commandLine{ CommandLine::Get() };
			const size_t numExecAt{ commandLine.GetNumOptionValues(u8"exec-at") };
			for (size_t index{ 0 }; index < numExecAt; ++index)
			{
				const std::optional<StringView> value{ commandLine.GetOptionValue(u8"exec-at", index) };
				if (!value)
				{
					continue;
				}
				const char8_t* data{ value->data() };
				const size_t size{ value->size() };
				size_t colon{ 0 };
				while (colon < size && data[colon] != u8':')
				{
					++colon;
				}
				const String frameText{ StringView{ data, colon } };
				const uint64_t frame{ std::strtoull(reinterpret_cast<const char*>(frameText.GetData()), nullptr, 10) };
				if (colon >= size || frame == 0)
				{
					if (_frameCount == 1)
					{
						ZEN_LOG(LogEngineLoop, Warning, u8"[--exec-at] 形式は <frame>:<line;line…>(frame は 1 以上): {Value}", *value);
					}
					continue;
				}
				if (_frameCount != frame)
				{
					continue;
				}
				size_t begin{ colon + 1 };
				while (begin < size)
				{
					size_t lineEnd{ begin };
					while (lineEnd < size && data[lineEnd] != u8';')
					{
						++lineEnd;
					}
					if (lineEnd > begin)
					{
						const StringView line{ data + begin, lineEnd - begin };
						const ConsoleRegistry::ExecuteResult result{ ConsoleRegistry::Get().ExecuteWithStatus(line) };
						if (result.succeeded)
						{
							ZEN_LOG(LogEngineLoop, Info, u8"[--exec-at {Frame}] {Line} -> {Result}", frame, line, result.message);
						}
						else
						{
							ZEN_LOG(LogEngineLoop, Warning, u8"[--exec-at {Frame}] {Line} -> {Result}", frame, line, result.message);
						}
					}
					begin = lineEnd + 1;
				}
			}
		}
	}

	void EngineLoop::UpdateScreenshotAutomation()
	{
		// 自動化: 指定フレームでスクリーンショット発行 / 終了(CI・自動チューニング用)。
		if (_screenshotFrame != 0 && !_screenshotDone && _frameCount >= _screenshotFrame)
		{
			bool shoot{ _screenshotSettleFrames == 0 };
			if (!shoot)
			{
				const TextureStreamer::Stats streaming{ _renderSystem->GetRenderTextureSystem().GetStreamer().GetStats() };
				const uint32_t inFlightLoads{ _resourceManager->CountInFlightLoads() };
				const uint32_t pendingTextures{ _renderSystem->GetRenderTextureSystem().PendingTextureCount() };
				// 「静か」= 直近で何も起きていない、だけでなく「要求を満たした」(目標 mip = 常駐 mip・転送中なし)まで見る。
				// I/O 待ち・予算による保留は目標と常駐の不一致として残るので、落ち着かずに上限でエラーになる。
				// メッシュの GPU への準備(§7-6)が残っている間は、まだ出ていない物がある。
				// 「描画側の待ち行列に残っている数」+「結線層が頼んで、まだ結果を受け取っていない数」。
				// マテリアルの PSO の準備(同じく §7-6)も数える(名前は pendingMeshes のまま = 「準備の残り」)。
				size_t pendingMeshes{ _renderSystem->GetRenderMeshSystem().PendingPreparationCount()
					+ _renderSystem->GetMaterialShaderCache().PendingDeferredCreationCount() };
				if (WorldRenderAttachment* const render{ _worldContext.Editor().Subsystems().Get<WorldRenderAttachment>() })
				{
					pendingMeshes += render->Binding().Bridge().PreparingMeshCount() + render->Binding().Bridge().PreparingMaterialCount();
				}
				if (World* const gameWorld{ _worldContext.Game() })
				{
					if (WorldRenderAttachment* const render{ gameWorld->Subsystems().Get<WorldRenderAttachment>() })
					{
						pendingMeshes += render->Binding().Bridge().PreparingMeshCount() + render->Binding().Bridge().PreparingMaterialCount();
					}
				}
				const bool quiet{ inFlightLoads == 0 && pendingTextures == 0 && pendingMeshes == 0 && streaming.mipsStreamedInLastFrame == 0
					&& streaming.mipsDroppedLastFrame == 0 && streaming.pendingTails == 0
					&& streaming.unsettledTextures == 0 && streaming.inFlightMips == 0 };
				// メッシュのページストリーミング(Docs/Design/MeshStreaming.md §9): 読み込み・導入待ちが無く、最後の導入より後の
				// 読み戻しを回収している。
				const MeshStreamer& meshStreamer{ _renderSystem->GetRenderMeshSystem().Streamer() };
				const bool meshQuiet{ meshStreamer.IsSettled() };
				_screenshotQuietFrames = (quiet && meshQuiet) ? _screenshotQuietFrames + 1 : 0;
				shoot = _screenshotQuietFrames >= _screenshotSettleFrames;
				if (!shoot && _frameCount >= _screenshotFrame + _screenshotMaxWaitFrames)
				{
					ZEN_LOG(LogEngineLoop, Error,
						u8"[screenshot] {Wait} フレーム待っても落ち着かないので撮らずに終了する(読み込み中 {Loads} / 表示待ちテクスチャ {Pending}"
						u8" / 直近の mip 読み込み {In} 追い出し {Out} / mip tail 読み込み中 {Tails} / 目標と常駐が違うテクスチャ {Unsettled}"
						u8" / 転送中の mip {InFlight} / メッシュのページ 読み込み中 {MeshLoading} 待ち {MeshWaiting} 収束 {MeshSettled})",
						_screenshotMaxWaitFrames, inFlightLoads, pendingTextures, streaming.mipsStreamedInLastFrame,
						streaming.mipsDroppedLastFrame, streaming.pendingTails, streaming.unsettledTextures, streaming.inFlightMips,
						meshStreamer.GetStats().policy.loading, meshStreamer.GetStats().policy.wantedNotLoaded, meshQuiet ? 1u : 0u);
					_screenshotDone = true;
					_exitRequested = true;
				}
			}
			if (shoot)
			{
				if (UiRenderer* renderer{ UiApplication::GetInstance() != nullptr
					? UiApplication::GetInstance()->GetRenderer() : nullptr })
				{
					renderer->RequestScreenshot(_screenshotName);
				}
				_screenshotDone = true;
				if (_screenshotSettleFrames != 0)
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[screenshot] フレーム {Frame} で撮影(落ち着いてから {Quiet} フレーム)",
						_frameCount, _screenshotQuietFrames);
					// 待ち合わせ付きでは --exit-frame は「ここまでしか走らない」上限。撮ったら書き出し(非同期・数フレーム後)を
					// 待って終える。
					if (_exitFrame != 0)
					{
						_exitFrame = _frameCount + 30;
					}
				}
			}
		}
	}

	void EngineLoop::UpdatePickDiagnostics()
	{
		// ピック診断(--pick-frame): 指定フレームで画面中央へピック要求を注入する。
		if (_pickFrame != 0 && _frameCount == _pickFrame && _renderSystem)
		{
			uint32_t width{ 640 };
			uint32_t height{ 360 };
			if (const ViewportContext* context{ _viewports.get(_mainViewportId) })
			{
				width = context->GetViewport().Width() / 2;
				height = context->GetViewport().Height() / 2;
			}
			// 要求は viewport(ゲーム側)に置く。次の Extract が PickRequestFramePacket へ移す。
			if (ViewportContext* const context{ _viewports.get(_mainViewportId) })
			{
				context->RequestPick(width, height);
			}
			ZEN_LOG(LogEngineLoop, Info, u8"[PickDiag] フレーム {Frame} で中央へピック要求", _frameCount);
		}
		// 診断の結果受け取り(要求の往復 = 受け渡し口 → 描画 → readback → 受け渡し口 を 1 本で確認できる)。
		if (_pickFrame != 0 && _frameCount > _pickFrame && _renderSystem)
		{
			uint32_t pickingId{ 0 };
			ViewportContext* const pickContext{ _viewports.get(_mainViewportId) };
			if (pickContext != nullptr && pickContext->TryTakePickResult(pickingId))
			{
				uint64_t entityRaw{ 0 };
				if (WorldRenderAttachment* render{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
				{
					entityRaw = render->Binding().ResolvePickingId(pickingId);
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[PickDiag] フレーム {Frame} で結果 pickingId={Id} entity={Entity}",
					_frameCount, pickingId, entityRaw);
			}
		}
	}
}
