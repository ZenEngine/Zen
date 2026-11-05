#include <ZnRenderCore/PassConstantsCapture.h>
#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/Diagnostics/GpuMemoryDump.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <cstdio>
#include <ZnCore/DateTime.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderSystem, Info, All);

	namespace
	{
		CVarBool GCVarRenderScaleVramLimit(u8"r.RenderScale.VramLimit", true,
			u8"ビデオメモリ予算を超えたら内部解像度の上限を自動で下げる(空きができたら戻す)。0 = 無効");
		CVarFloat GCVarRenderScaleVramLimitMin(u8"r.RenderScale.VramLimitMin", 0.5f,
			u8"r.RenderScale.VramLimit で下げる内部解像度比の下限(0.25..1)");

		// renderpipeline.dump の対象(最初に生成された RenderSystem = アプリのもの。テストの多重生成では最初のだけ)。
		RenderSystem* g_consoleRenderSystem{ nullptr };

		ConsoleCommand g_cmdRenderPipelineDump{
			u8"renderpipeline.dump",
			u8"viewport パイプラインの計画(分岐ごとの実行順とその理由・宣言・検証落ち・成果配置)と直近の Render(分岐・飛ばしたノード)をログへ出す。 renderpipeline.dump [viewportId](省略で全部)",
			[](Span<const StringView> args)
			{
				if (g_consoleRenderSystem == nullptr)
				{
					ZEN_LOG(LogRenderSystem, Warning, u8"[renderpipeline.dump] RenderSystem 未初期化");
					return;
				}
				uint64_t viewportId{ ~0ull };
				if (!args.empty())
				{
					const std::string text{ reinterpret_cast<const char*>(args[0].data()), args[0].size() };
					viewportId = std::strtoull(text.c_str(), nullptr, 10);
				}
				g_consoleRenderSystem->DumpViewportPipelines(viewportId);
			}
		};

		ConsoleCommand g_cmdGpuMemory{
			u8"gpu.memory",
			u8"GPU メモリの内訳(OS の使用量/予算・用途別の割当量・ヒープ量・mip を省いた場合の理論削減量)をログへ出す。"
			u8"数字は確保量で物理 VRAM の常駐量ではない。 gpu.memory [N](N = 割当量の大きいテクスチャ上位件数。既定 20)",
			[](Span<const StringView> args)
			{
				if (g_consoleRenderSystem == nullptr)
				{
					ZEN_LOG(LogRenderSystem, Warning, u8"[gpu.memory] RenderSystem 未初期化");
					return;
				}
				uint32_t topCount{ 20 };
				if (!args.empty())
				{
					const std::string text{ reinterpret_cast<const char*>(args[0].data()), args[0].size() };
					topCount = static_cast<uint32_t>(std::strtoul(text.c_str(), nullptr, 10));
				}
				g_consoleRenderSystem->GetDevice().LogVideoMemoryStatistics(topCount);
				const TextureStreamer::Stats streaming{ g_consoleRenderSystem->GetRenderTextureSystem().GetStreamer().GetStats() };
				constexpr double kMB{ 1024.0 * 1024.0 };
				ZEN_LOG(LogRenderSystem, Info,
					u8"  テクスチャストリーミング: {Textures} 枚(常駐要求あり {Requested} 枚・要求 {Requests} 件・守るタイル {Committed:.1f} MB)、"
					u8"常駐タイル {Resident:.1f} MB / タイルヒープ {Heaps:.1f} MB({HeapCount} 個)、"
					u8"直近フレーム 読み込み {In} mip / 追い出し {Out} mip、解放待ち {Pending}",
					streaming.streamedTextures, streaming.requestedTextures, streaming.residencyRequests,
					static_cast<double>(streaming.committedBytes) / kMB, static_cast<double>(streaming.residentBytes) / kMB,
					static_cast<double>(streaming.tileHeapBytes) / kMB, streaming.tileHeapCount,
					streaming.mipsStreamedInLastFrame, streaming.mipsDroppedLastFrame, streaming.pendingReleases);
			}
		};

		// ファイル名に使える文字だけを残す(パスの区切り・空白は受けない = 出力先は ProjectSaved/GpuMemory/ に固定)。
		[[nodiscard]] String SanitizeDumpFileName(const StringView name)
		{
			String result{};
			for (const char8_t c : name)
			{
				const bool allowed{ (c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z') || (c >= u8'0' && c <= u8'9')
					|| c == u8'_' || c == u8'-' || c == u8'.' };
				if (allowed && result.Len() < 120)
				{
					result += c;
				}
			}
			return result;
		}

		ConsoleCommand g_cmdGpuMemoryDump{
			u8"gpu.memdump",
			u8"GPU メモリの内訳(全リソース・RenderGraph の一時ヒープとピーク・ストリーミング)を JSON で ProjectSaved/GpuMemory/ へ書く"
			u8"(描画フレームの末尾に 1 回。書いたパスはログに出る。形式は Docs/Design/GpuMemoryView.md)。 gpu.memdump [ファイル名](省略でタイムスタンプ名)",
			[](Span<const StringView> args)
			{
				if (g_consoleRenderSystem == nullptr)
				{
					ZEN_LOG(LogRenderSystem, Warning, u8"[gpu.memdump] RenderSystem 未初期化");
					return;
				}
				g_consoleRenderSystem->RequestGpuMemoryDump(args.empty() ? StringView{} : args[0]);
			}
		};
	}

	void RenderSystem::RequestGpuMemoryDump(const StringView fileName)
	{
		_gpuMemoryDumpFileName = SanitizeDumpFileName(fileName);
		_gpuMemoryDumpRequested = true;
	}

	void RenderSystem::WriteGpuMemoryDump(const StringView fileName)
	{
		const DateTime now{ DateTime::Now() };
		const rhi::VideoMemoryBreakdown breakdown{ _device->CollectVideoMemoryBreakdown(UINT32_MAX) }; // 全件
		const RenderGraphResourcePool::MemoryStats transient{ _transientPool.CollectMemoryStats() };
		const TextureStreamer::Stats streaming{ _renderTextures.GetStreamer().GetStats() };
		GpuMemoryDumpInput input{};
		input.breakdown = &breakdown;
		input.transient = &transient;
		input.streaming = &streaming;
		input.frameIndex = _renderFrameIndex;
		input.capturedAt = now;
		input.backend = String{ rhi::kBackendName };
		const String json{ BuildGpuMemoryDumpJson(input) };
		if (json.Len() == 0)
		{
			ZEN_LOG(LogRenderSystem, Error, u8"[gpu.memdump] JSON を組み立てられませんでした");
			return;
		}

		String name{ fileName };
		if (name.Len() == 0)
		{
			char buffer[64]{};
			std::snprintf(buffer, sizeof(buffer), "GpuMemory_%04d%02u%02u_%02u%02u%02u.json",
				now.year, now.month, now.day, now.hour, now.minute, now.second);
			name = String{ reinterpret_cast<const char8_t*>(buffer) };
		}
		else if (!name.ToView().EndsWith(StringView{ u8".json" }))
		{
			name += StringView{ u8".json" };
		}
		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		const Path directory{ PathOps::Combine(Paths::ProjectSavedDirectory(), u8"GpuMemory") };
		files.MakeDirectoryTree(directory);
		const Path outPath{ PathOps::Combine(directory, name.ToView()) };
		const std::unique_ptr<IFileHandle> handle{ files.OpenWrite(outPath.ToView()) };
		const bool written{ handle != nullptr && handle->Write(Span<const std::byte>{
			reinterpret_cast<const std::byte*>(json.GetData()), json.Len() }) };
		if (handle != nullptr)
		{
			handle->Flush();
		}
		if (!written)
		{
			ZEN_LOG(LogRenderSystem, Error, u8"[gpu.memdump] 書き出せません: {Path}", StringView{ outPath.c_str() });
			return;
		}
		ZEN_LOG(LogRenderSystem, Info, u8"[gpu.memdump] GPU メモリのダンプを書きました: {Path}(OS の使用量 {Usage} MB / 予算 {Budget} MB)",
			StringView{ outPath.c_str() }, breakdown.status.usageBytes >> 20, breakdown.status.budgetBytes >> 20);
	}

	void RenderSystem::DumpViewportPipelines(const uint64_t viewportId) const
	{
		size_t dumped{ 0 };
		for (const auto& [id, pipeline] : _viewportPipelines)
		{
			if (viewportId != ~0ull && id != viewportId)
			{
				continue;
			}
			const auto stateIt{ _viewStates.find(id) };
			const RenderPipelineExecution* const execution{ stateIt != _viewStates.end() ? &stateIt->second->pipelineExecution : nullptr };
			ZEN_LOG(LogRenderSystem, Info, u8"[renderpipeline.dump] viewport {Id}", id);
			const std::u8string text{ pipeline->DescribePlan(execution) };
			// 1 行ずつ(ログの 1 レコード = 1 行。長文を 1 レコードにしない)。
			size_t begin{ 0 };
			while (begin < text.size())
			{
				size_t end{ text.find(u8'\n', begin) };
				if (end == std::u8string::npos) { end = text.size(); }
				const std::u8string line{ text.substr(begin, end - begin) };
				ZEN_LOG(LogRenderSystem, Info, u8"{Line}", line.c_str());
				begin = end + 1;
			}
			++dumped;
		}
		if (dumped == 0)
		{
			ZEN_LOG(LogRenderSystem, Warning, u8"[renderpipeline.dump] 該当する viewport パイプラインがありません(id={Id})", viewportId);
		}
	}

	RenderSystem::RenderSystem(std::unique_ptr<rhi::Device> device)
		: _device{ std::move(device) }
		, _uploads{ *_device }
		, _samplers{ *_device }
		, _renderTextures{ *_device, _uploads }
		, _renderMeshes{ *_device, _uploads }
		, _shaders{}
		, _materials{ *_device }
		, _materialCollections{ *_device }
		, _renderTerrains{ *_device, _uploads, _materials }
		, _materialShaders{ *_device, _shaders }
		, _psoCache{ *_device }
		, _rtSurfaceBake{ *_device, _shaders, _materials }
		, _transientPool{ *_device }
	{
		RegisterDefaultRenderPipelineNodes(); // 語彙(未登録の id だけ。プラグインの差し替えは上書きしない)
		if (g_consoleRenderSystem == nullptr)
		{
			g_consoleRenderSystem = this; // renderpipeline.dump の対象
		}
	}

	RenderSystem::~RenderSystem() // メンバ逆順: pipeline 群 → サービス群 → device の順で破棄される
	{
		if (g_consoleRenderSystem == this)
		{
			g_consoleRenderSystem = nullptr;
		}
	}

	void RenderSystem::RegisterScene(RenderScene& scene)
	{
		_scenes.push_back(&scene);
	}

	void RenderSystem::UnregisterScene(RenderScene& scene)
	{
		const auto it{ std::find(_scenes.begin(), _scenes.end(), &scene) };
		ZEN_ASSERT_MSG(it != _scenes.end(), u8"未登録の RenderScene を UnregisterScene した");
		if (it != _scenes.end())
		{
			_scenes.erase(it);
		}
	}

	uint32_t RenderSystem::PrefetchView(const RenderView& view, const MeshFeature& meshes, const uint32_t maxWaitFrames)
	{
		std::vector<TextureResidencyRequest> requests{};
		_renderTextures.GetStreamer().PrefetchView(view, meshes, requests);
		const uint32_t ticket{ _nextViewPrefetchTicket++ };
		ViewPrefetch& prefetch{ _viewPrefetches[ticket] };
		prefetch.gate = TextureResidencyGate{ std::move(requests), maxWaitFrames };
		return ticket;
	}

	RenderSystem::ViewPrefetchState RenderSystem::GetViewPrefetchState(const uint32_t ticket) const noexcept
	{
		const auto it{ _viewPrefetches.find(ticket) };
		return it != _viewPrefetches.end() ? it->second.state : ViewPrefetchState::Unknown;
	}

	void RenderSystem::CancelViewPrefetch(const uint32_t ticket)
	{
		const auto it{ _viewPrefetches.find(ticket) };
		if (it == _viewPrefetches.end() || it->second.state != ViewPrefetchState::Waiting)
		{
			return;
		}
		ZEN_LOG(LogRenderSystem, Info, u8"[prefetch] チケット {Ticket} を打ち切りました(要求 {Count} 件を返す)",
			ticket, static_cast<uint32_t>(it->second.gate.Requests().size()));
		it->second.gate.Release(_renderTextures.GetStreamer());
		it->second.state = ViewPrefetchState::Cancelled;
		it->second.settledFrame = _renderFrameIndex;
	}

	void RenderSystem::PrefetchAfterCut(const uint64_t viewportId, const RenderView& view, const MeshFeature& meshes)
	{
		constexpr uint32_t kCutPrefetchMaxFrames{ 60 };
		if (const auto previous{ _cutPrefetchByViewport.find(viewportId) }; previous != _cutPrefetchByViewport.end())
		{
			CancelViewPrefetch(previous->second); // カットが続いた = 古いショットは待たない
		}
		_cutPrefetchByViewport[viewportId] = PrefetchView(view, meshes, kCutPrefetchMaxFrames);
	}

	uint32_t RenderSystem::LastCutPrefetch(const uint64_t viewportId) const noexcept
	{
		const auto it{ _cutPrefetchByViewport.find(viewportId) };
		return it != _cutPrefetchByViewport.end() ? it->second : 0u;
	}

	void RenderSystem::PollViewPrefetches()
	{
		constexpr uint64_t kKeepSettledFrames{ 600 }; // 終端の記録は状態を聞けるよう少し残す
		for (auto it{ _viewPrefetches.begin() }; it != _viewPrefetches.end();)
		{
			ViewPrefetch& prefetch{ it->second };
			if (prefetch.state == ViewPrefetchState::Waiting)
			{
				switch (prefetch.gate.Poll(_renderTextures.GetStreamer()))
				{
				case TextureResidencyGate::State::Waiting:  break;
				case TextureResidencyGate::State::Ready:    prefetch.state = ViewPrefetchState::Ready; break;
				case TextureResidencyGate::State::Degraded: prefetch.state = ViewPrefetchState::Degraded; break;
				case TextureResidencyGate::State::TimedOut: prefetch.state = ViewPrefetchState::TimedOut; break;
				}
				if (prefetch.state != ViewPrefetchState::Waiting)
				{
					const TextureResidencySummary summary{ _renderTextures.GetStreamer().SummarizeResidency(prefetch.gate.Requests()) };
					ZEN_LOG(LogRenderSystem, Info, u8"[prefetch] チケット {Ticket} 終端 {State}(2=揃/3=失敗混在/4=時間切れ): 要求 {Count} 件 = 揃 {Ready} / 失敗 {Failed} / 待 {Pending}",
						it->first, static_cast<uint32_t>(prefetch.state), static_cast<uint32_t>(prefetch.gate.Requests().size()),
						summary.ready, summary.failed, summary.pending);
					prefetch.gate.Release(_renderTextures.GetStreamer()); // 終端 = 要求を返す(以後は見積もりの管理)
					prefetch.settledFrame = _renderFrameIndex;
				}
			}
			else if (_renderFrameIndex > prefetch.settledFrame + kKeepSettledFrames)
			{
				it = _viewPrefetches.erase(it);
				continue;
			}
			++it;
		}
	}

	void RenderSystem::BeginRenderFrame()
	{
		ZEN_ASSERT_MSG(!_inRenderFrame, u8"BeginRenderFrame が EndRenderFrame を挟まずに 2 回呼ばれた");
		_inRenderFrame = true;
		_device->BeginFrame();       // transient リング前進 + MaxFramesInFlight 前のフェンス待ち + 遅延解放
		PassConstantsCapture::BeginFrame(); // 切り分け用(r.Debug.DumpPassConstants): このフレームの定数を取り込む
		_uploads.RetireCompleted();  // フェンス完了済みアップロードページの回収

		// ビデオメモリ予算に応じた内部解像度の上限(Device::BeginFrame が今フレームの予算/使用量を確定した直後)。
		_videoMemoryRenderScaleLimit.Update(_device->GetVideoMemoryStatus(), _renderFrameIndex,
			VideoMemoryRenderScaleLimit::Settings{
				.enabled = GCVarRenderScaleVramLimit.Get(),
				.minScale = GCVarRenderScaleVramLimitMin.Get() });

		// テクスチャストリーミング: 前フレームの要求(ViewportRenderer の見積もり)から読み込み/追い出しを決める。
		// 予算超過時は mip を先に落とす(内部解像度の自動制限は 120 フレーム待つので後から効く)。
		_renderTextures.BeginFrame(); // + 全 mip が揃ったテクスチャの記録(結線層の再解決用)
		// メッシュのページストリーミング: 前のフレームの使用・要求の読み戻し → 読み込み → 導入 / 追い出し(コピーは各グラフの頭で積む)。
		_renderMeshes.BeginFrame();
		PollViewPrefetches();         // 先読みのゲート(揃った / 失敗 / 時間切れ = 要求を返す)

		// 完了したピック結果の回収。Device::BeginFrame が MaxFramesInFlight 前のフレームの完了を待った直後なので、
		// そのフレームの readback はここで読める(= ゲーム側は同じ tick の PreRender で結果を受け取れる)。
		for (auto& [viewportId, pipeline] : _viewportPipelines)
		{
			uint32_t pickingId{ 0 };
			if (pipeline->TryConsumePick(_renderFrameIndex, pickingId))
			{
				_pickResults.push_back(PickResult{ viewportId, pickingId });
			}
		}
		// 受け取り手のいない結果(診断用の要求など)を溜め込まない。古い順に捨てる。
		constexpr size_t kMaxPendingPickResults{ 16 };
		if (_pickResults.size() > kMaxPendingPickResults)
		{
			_pickResults.erase(_pickResults.begin(),
				_pickResults.end() - static_cast<std::ptrdiff_t>(kMaxPendingPickResults));
		}
	}

	void RenderSystem::RequestPick(const uint64_t viewportId, const uint32_t x, const uint32_t y)
	{
		for (PickRequest& request : _pickRequests)
		{
			if (request.viewportId == viewportId)
			{
				request.x = x; // 後勝ち
				request.y = y;
				return;
			}
		}
		_pickRequests.push_back(PickRequest{ viewportId, x, y });
	}

	bool RenderSystem::TryTakePickResult(const uint64_t viewportId, uint32_t& outPickingId)
	{
		for (size_t i{ 0 }; i < _pickResults.size(); ++i)
		{
			if (_pickResults[i].viewportId == viewportId)
			{
				outPickingId = _pickResults[i].pickingId;
				_pickResults.erase(_pickResults.begin() + static_cast<std::ptrdiff_t>(i));
				return true;
			}
		}
		return false;
	}

	void RenderSystem::DispatchViewportRequests(const uint64_t viewportId, RenderPipeline& pipeline)
	{
		for (size_t i{ 0 }; i < _pickRequests.size(); ++i)
		{
			if (_pickRequests[i].viewportId == viewportId)
			{
				pipeline.RequestPick(_pickRequests[i].x, _pickRequests[i].y);
				_pickRequests.erase(_pickRequests.begin() + static_cast<std::ptrdiff_t>(i));
				return; // viewport ごとに高々 1 件(RequestPick が後勝ちで畳む)
			}
		}
	}

	void RenderSystem::PublishDebugDraw(const float deltaSeconds)
	{
		for (RenderScene* scene : _scenes)
		{
			scene->DebugLines().PublishFrame(deltaSeconds);
		}
	}

	void RenderSystem::EndRenderFrame()
	{
		ZEN_ASSERT_MSG(!RenderSceneWriteGate::IsFrozen(),
			u8"EndRenderFrame は全窓の Execute 後(freeze 解除後)に呼ぶこと");
		ZEN_ASSERT_MSG(_inRenderFrame, u8"EndRenderFrame が BeginRenderFrame と対になっていない");
		// RenderGraph の一時リソースのプール: キャッシュのエージング・使われないヒープの破棄(全窓の Execute の後 = 1 フレーム 1 回)。
		_transientPool.EndFrame();
		PassConstantsCapture::EndFrame(); // 取り込んだ定数をログへ(取り込んでいなければ何もしない)
		if (_gpuMemoryDumpRequested)
		{
			_gpuMemoryDumpRequested = false;
			WriteGpuMemoryDump(_gpuMemoryDumpFileName.ToView()); // 一時ヒープのピーク = いま終わったフレームの値
		}
		// 描いた状態が次フレームの prev になる。描かれなかったシーン(非表示のプレビュー等)も進める =
		// 再表示の初回に古い prev との差分が velocity に出ない。
		for (RenderScene* scene : _scenes)
		{
			scene->EndRenderFrame();
		}
		// retire 済み旧世代の実破棄(所有はここ = 全シーン共有。in-flight の GPU 参照は RHI の遅延破棄が守る)。
		// 保持者の付け替えは retire と同じ同期点(結線層の flush)で行う契約 = 以後の描画は旧世代を読まない。
		_renderTerrains.DrainRetired();
		_renderMeshes.DrainRetired();
		_renderTextures.DrainRetired();

		_device->EndFrame(); // このフレームの GPU 作業は全 Submit 済み = フレーム末フェンスを打つ
		++_renderFrameIndex;
		_inRenderFrame = false;
	}

	RenderPipeline& RenderSystem::GetOrCreateViewportPipeline(
		const uint64_t viewportId, const RenderPipelineDesc& desc)
	{
		const auto it{ _viewportPipelines.find(viewportId) };
		if (it != _viewportPipelines.end())
		{
			RenderPipeline& pipeline{ *it->second };
			if (pipeline.RegistryGeneration() != RenderPipelineNodeRegistry::Get().Generation())
			{
				// 登録簿/カスタマイザの世代が進んだ(プラグインの load/unload・r.XeSS 等の切替)。ノードは永続リソース
				// (履歴以外の GPU 実体・SDK コンテキスト)を所有するので、破棄前に GPU を待つ(切替は稀な操作)。
				_device->WaitIdle();
				RebuildReport report{};
				RebuildPipeline(viewportId, pipeline, report);
			}
			return pipeline;
		}
		return *_viewportPipelines.emplace(viewportId,
			std::make_unique<RenderPipeline>(*_device, _shaders, _psoCache, desc)).first->second;
	}

	RenderPipeline* RenderSystem::FindViewportPipeline(const uint64_t viewportId) noexcept
	{
		const auto it{ _viewportPipelines.find(viewportId) };
		return it != _viewportPipelines.end() ? it->second.get() : nullptr;
	}

	RenderSystem::RebuildReport RenderSystem::RebuildStalePipelines()
	{
		const uint64_t generation{ RenderPipelineNodeRegistry::Get().Generation() };
		RebuildReport report{};
		for (auto& [id, pipeline] : _viewportPipelines)
		{
			if (pipeline->RegistryGeneration() == generation)
			{
				continue;
			}
			RebuildPipeline(id, *pipeline, report);
		}
		return report;
	}

	void RenderSystem::RebuildPipeline(const uint64_t viewportId, RenderPipeline& pipeline, RebuildReport& report)
	{
		if (pipeline.Rebuild())
		{
			++report.rebuilt;
			return;
		}
		// Recipe が通らない(プラグインのノードが消えた/能力が欠けた)。標準 Recipe へ戻して古いコードへの参照を断つ。
		ZEN_LOG(LogRenderSystem, Warning,
			u8"[RenderSystem] viewport {Id} のパイプラインは現在の登録簿では Recipe を再構成できません。標準 Recipe へフォールバックします",
			viewportId);
		if (pipeline.RebuildWithRecipe(DefaultRenderPipelineRecipe(pipeline.Settings())))
		{
			++report.fellBack;
		}
		else
		{
			ZEN_LOG(LogRenderSystem, Error,
				u8"[RenderSystem] viewport {Id} のパイプラインは標準 Recipe でも再構成できません(古い実体のまま。プラグインを unload してはいけない)",
				viewportId);
			++report.failed;
		}
	}

	void RenderSystem::DestroyViewportPipeline(const uint64_t viewportId)
	{
		// ゲーム側(viewport の所有者)が描画側の所有物を壊す寿命操作。描画中は契約違反、それ以外は窓外書き込みとして
		// 数える(sim と描画を重ねる段では「描画側が手持ちのフレームを処理し終えるまで待つ」バリアの内側へ入れる)。
		RenderSceneWriteGate::NoteWrite(u8"RenderSystem::DestroyViewportPipeline");
		_viewportPipelines.erase(viewportId);
		// この viewport 宛ての要求/結果は宛先ごと消える(同じ id の再利用で古い結果を拾わない)。
		std::erase_if(_pickRequests, [viewportId](const PickRequest& r) { return r.viewportId == viewportId; });
		std::erase_if(_pickResults, [viewportId](const PickResult& r) { return r.viewportId == viewportId; });
	}

	ViewportHistory& RenderSystem::GetOrCreateViewState(const uint64_t viewportId)
	{
		const auto it{ _viewStates.find(viewportId) };
		if (it != _viewStates.end())
		{
			return *it->second;
		}
		return *_viewStates.emplace(viewportId, std::make_unique<ViewportHistory>(*_device)).first->second;
	}

	ViewportHistory* RenderSystem::FindViewState(const uint64_t viewportId) noexcept
	{
		const auto it{ _viewStates.find(viewportId) };
		return it != _viewStates.end() ? it->second.get() : nullptr;
	}

	void RenderSystem::DestroyViewState(const uint64_t viewportId)
	{
		RenderSceneWriteGate::NoteWrite(u8"RenderSystem::DestroyViewState"); // DestroyViewportPipeline と同じ寿命操作
		_viewStates.erase(viewportId);
	}

	GpuMaterial RenderSystem::RegisterDevFallbackMaterial(uint32_t albedoSrvIndex)
	{
		// 中立グレー(GpuMaterial 既定の baseColor=0.8)。彩度のある既定色は白ライトでも色被りして見えるため
		// 使わない(以前パレット先頭の赤が「既定で赤い」の原因になっていた)。
		GpuMaterial record{};
		record.albedoTextureIndex = albedoSrvIndex;
		const uint32_t paramOffset{ _materials.Register(record) };
		// 既定(fallback)マテリアルとして宣言する。上書きマテリアルを持たない slot は結線層
		// (RenderSceneBinder)がこれで描く(使用時に MaterialSystem から読む)。
		// GPU 反映は RenderPipeline がフレーム先頭で積む MaterialSystem::Flush が行う。
		_materials.SetFallbackParamOffset(paramOffset);
		return record;
	}
}
