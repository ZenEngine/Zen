#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Tasks/ThreadPool.h>
#include <ZnIo/IoService.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <optional>
#include <thread>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogResourceManager, Info, All);

	/**
	* ローダスレッド一式。worker は「ファイル読み+decode」だけを行い、行(_rows)には一切触らない。
	* 状態遷移・正本登録・依存合流は全てゲームスレッドの PumpLoads(mutex は queued/completed/stop のみ守る)。
	*/
	struct ResourceManager::AsyncLoadState final
	{
		/** decode 失敗の分類(即時ログ用。worker が書き、PumpLoads が理由付きで 1 回だけ警告する)。 */
		enum class LoadFailure : uint8_t
		{
			None,
			HeaderUnreadable, // ファイルが開けない/ZNAS ヘッダが読めない(ファイル無し・破損)
			NoFactory,        // アセット型の factory 未登録(未知型)
			PayloadUnreadable,// payload チャンクの読み込み失敗(破損/切り詰め)
			DecodeFailed,     // LoadProduct 失敗(product version 不一致=旧 cooked を含む)
		};

		struct PendingItem final
		{
			// 発行時(ゲームスレッド)に確定する入力。以後 worker は読むだけ。
			Guid guid{};
			std::u8string path{};
			uint32_t rowGeneration{ 0 };  // 発行時の行世代(Reload で古くなった結果を捨てる)
			// decode 出力。worker が書き、completed キュー経由でゲームスレッドが読む(mutex が順序を作る)。
			std::unique_ptr<Resource> decoded{};
			std::vector<Guid> hardImports{};
			struct ImportUsage final
			{
				Guid guid{};
				AssetRefUsage usage{ AssetRefUsage::None };
				AssetRefKind kind{ AssetRefKind::Hard };
			};
			std::vector<ImportUsage> importUsages{}; // ImportMap 行の使われ方(宣言のあるものだけ)
			bool failed{ false };
			LoadFailure failure{ LoadFailure::None }; // failed=true の理由(ログ用)
			// I/O の段(worker が書き、I/O の完了通知 → readable キュー経由で decode の段が読む。mutex が順序を作る)。
			std::optional<AssetFileHeader> header{};
			ProductStorage payload{};
			IoRequestHandle read{};  // 読み込み中の要求(完了したら手放す)
			bool readFailed{ false };
			std::atomic<bool> started{ false }; // GetState の Queued/Loading 区別(観測用のみ)

			// EnsureCpuBulk: 行状態は変えず、decode 結果を正本へ AdoptBulk する特殊アイテム。
			bool bulkRefetch{ false };
			std::vector<ResourceLoadRequestPtr> bulkWaiters{};
		};

		std::mutex mutex{};               // queued / completed / stop を守る
		std::condition_variable workCv{}; // worker の起床(投入/停止)
		std::condition_variable doneCv{}; // Wait() の完了到着待ち
		std::deque<std::shared_ptr<PendingItem>> queued{};
		std::deque<std::shared_ptr<PendingItem>> readable{}; // payload を読み終えた(decode 待ち)
		uint32_t readsInFlight{ 0 };                          // IoService へ出して完了していない読み込みの数
		std::vector<std::shared_ptr<PendingItem>> completed{};
		bool stop{ false };
		// ゲームスレッド専用: 発行済み(未適用)の guid → 最新 item(重複発行防止+GetState 観測)。
		std::unordered_map<Guid, std::shared_ptr<PendingItem>> inFlight{};
		// ゲームスレッド専用: bulk 再取得の in-flight(通常ロードと独立に共有する)。
		std::unordered_map<Guid, std::shared_ptr<PendingItem>> bulkInFlight{};
		std::thread thread{};
		// payload の読み込み(I/O)。ヘッダを読んだ資産の payload の範囲を IoService へ出し、複数を同時に読む
		// (DirectStorage の有無は IoService の backend が吸収する。今は FileSystem のワーカー読み)。decode は thread 1 本のまま。
		std::unique_ptr<ThreadPool> ioPool{};
		std::unique_ptr<IoService> io{};
	};

	namespace
	{
		// 同時に読む payload の上限(メモリの山を抑える。読み終えたものから decode する)。
		constexpr uint32_t kMaxReadsInFlight{ 16 };
		constexpr uint32_t kIoWorkers{ 4 };
	}

	ResourceManager::ResourceManager()
		: _async{ std::make_unique<AsyncLoadState>() }
	{
		_async->ioPool = std::make_unique<ThreadPool>(ThreadPoolDesc{ .workerCount = kIoWorkers });
		_async->io = std::make_unique<IoService>(IoServiceDesc{ .ioWorkerPool = _async->ioPool.get() });
		_async->thread = std::thread([this]
			{
				AsyncLoadState& async{ *_async };
				const auto findFactory = [this](const AssetTypeId typeId) -> ResourceFactoryFn
				{
					const std::scoped_lock factoryLock{ _factoryMutex };
					const auto it{ _factories.find(typeId) };
					return it != _factories.end() ? it->second : nullptr;
				};
				// decode: factory → LoadProduct(payload は I/O の段が読み終えている)。レジストリ/行には触らない
				// (適用・遷移はゲームスレッドの PumpLoads)。失敗は段階を分類して残す(PumpLoads が理由付きで即時ログ)。
				const auto decode = [&](AsyncLoadState::PendingItem& item)
				{
					std::unique_ptr<Resource> resource{};
					if (!item.header)
					{
						item.failure = AsyncLoadState::LoadFailure::HeaderUnreadable;
					}
					else if (const ResourceFactoryFn factory{ findFactory(item.header->assetTypeId) }; factory == nullptr)
					{
						item.failure = AsyncLoadState::LoadFailure::NoFactory;
					}
					else if (item.readFailed)
					{
						item.failure = AsyncLoadState::LoadFailure::PayloadUnreadable;
					}
					else
					{
						resource = factory();
						resource->SetSourceGuid(item.header->assetGuid.IsValid() ? item.header->assetGuid : item.guid);
						// payload の所有権は ctx ごと LoadProduct へ渡す(実装が move で奪う=view の裏付け)。
						ResourceLoadContext loadCtx{ std::move(item.payload), *item.header, item.path.c_str() };
						if (resource->LoadProduct(loadCtx))
						{
							item.decoded = std::move(resource);
							item.hardImports = item.header->HardImportGuids(); // fan-out は Hard 参照のみ
							for (const AssetImportRow& row : item.header->imports)
							{
								if (row.usage != AssetRefUsage::None)
								{
									item.importUsages.push_back({ .guid = row.guid, .usage = row.usage, .kind = row.kind });
								}
							}
						}
						else
						{
							item.failure = AsyncLoadState::LoadFailure::DecodeFailed;
						}
					}
					item.failed = (item.decoded == nullptr);
					item.read = IoRequestHandle{}; // 完了した要求を手放す(完了通知の捕捉との循環を切る)
				};
				for (;;)
				{
					std::shared_ptr<AsyncLoadState::PendingItem> item{};
					bool readDone{ false };
					{
						std::unique_lock lock{ async.mutex };
						async.workCv.wait(lock, [&]
							{
								return async.stop || !async.readable.empty()
									|| (!async.queued.empty() && async.readsInFlight < kMaxReadsInFlight);
							});
						if (async.stop)
						{
							return;
						}
						// 読み終えたもの(decode)が先 = 読み込みの山の間も完成が進む。
						if (!async.readable.empty())
						{
							item = std::move(async.readable.front());
							async.readable.pop_front();
							readDone = true;
						}
						else
						{
							item = std::move(async.queued.front());
							async.queued.pop_front();
						}
					}
					if (!readDone)
					{
						item->started.store(true, std::memory_order_relaxed);
						// ヘッダは小さいのでここで読む。payload は IoService へ出し、読み終えたら readable へ戻ってくる。
						item->header = ReadAssetFileHeader(item->path.c_str());
						const bool canRead{ item->header && findFactory(item->header->assetTypeId) != nullptr };
						if (canRead && item->header->payloadLength > 0)
						{
							const uint64_t length{ item->header->payloadLength };
							item->payload = ProductStorage::Allocate(static_cast<size_t>(length));
							IoRequest request{};
							request.source = IoSource{ Path{ StringView{ item->path.c_str() } }, item->header->payloadOffset, length };
							request.destination = IoDestination{ IoDestinationType::CpuMemory, item->payload.MutableBytes().data(), length };
							{
								const std::scoped_lock lock{ async.mutex };
								++async.readsInFlight;
							}
							item->read = async.io->Read(request);
							AsyncLoadState* const state{ &async };
							item->read.OnCompleted([state, item, length](const IoResult& result)
								{
									item->readFailed = !result.Succeeded() || result.bytesRead != length;
									{
										const std::scoped_lock lock{ state->mutex };
										--state->readsInFlight;
										state->readable.push_back(item);
									}
									state->workCv.notify_all();
								});
							continue;
						}
					}
					decode(*item);
					{
						const std::scoped_lock lock{ async.mutex };
						async.completed.push_back(std::move(item));
					}
					async.doneCv.notify_all();
				}
			});
	}

	ResourceManager::~ResourceManager()
	{
		// ローダスレッドを先に畳む(以後 worker はどこにも触らない)。decode 済み未適用分は正本化されない
		// まま unique_ptr が解放する(参照カウント 0 の生 delete=安全)。
		{
			const std::scoped_lock lock{ _async->mutex };
			_async->stop = true;
		}
		_async->workCv.notify_all();
		_async->doneCv.notify_all();
		if (_async->thread.joinable())
		{
			_async->thread.join();
		}
		// 読み込み中の payload の I/O を畳む(完了通知は async の mutex / キューへ触るので、async より先に止める)。
		_async->ioPool->Shutdown();
		{
			const std::scoped_lock lock{ _async->mutex };
			for (const std::shared_ptr<AsyncLoadState::PendingItem>& item : _async->readable)
			{
				item->read = IoRequestHandle{}; // 完了通知の捕捉(item)との循環を切る
			}
			_async->readable.clear();
		}

		// 未完了リクエストの waiters(shared_ptr)は行ごと破棄される(Wait 不可は Request 側の契約)。
		_rows.clear();
		_previousGenerations.clear(); // 旧世代のピンを外す(下の回収で参照ゼロなら消える)

		// 浮遊(detach 済み)の参照ゼロを先に回収してから畳む。
		CollectGarbage();

		// owner を外す。以後に参照が残る Resource は zombie となり、最後の Release が CPU 実体を delete する
		// (World のコンポーネントが本マネージャより長生きしても安全)。
		for (Resource* resource : _allLive)
		{
			resource->_owner = nullptr;
		}
		// 正本(unique_ptr 所有)のうち参照が残るものは所有を手放す(zombie 化)。参照ゼロは unique_ptr が delete。
		for (auto& [guid, owned] : _resources)
		{
			if (owned && owned->RefCount() > 0)
			{
				(void)owned.release();
			}
		}
	}

	//--- 寿命(v1 検証済み意味論の再実装)---------------------------------------------------

	uint32_t ResourceManager::CountInFlightLoads() const noexcept
	{
		uint32_t count{ 0 };
		for (const auto& [id, row] : _rows)
		{
			if (row.state == ResourceState::Queued || row.state == ResourceState::Loading
				|| row.state == ResourceState::PayloadReady)
			{
				++count;
			}
		}
		// CPU bulk の読み直し(EnsureCpuBulk。例: 追い出し済みマテリアルの再取得)は行の状態を変えないので別に数える。
		if (_async)
		{
			count += static_cast<uint32_t>(_async->bulkInFlight.size());
		}
		return count;
	}

	void ResourceManager::OnZeroRef(const Resource* resource) noexcept
	{
		// main thread 前提(ロード/解放とも)。二重積みは _inDeadRow で防ぐ(復活時は drain が旗を戻す)。
		if (!resource->_inDeadRow)
		{
			resource->_inDeadRow = true;
			_deadRow.push_back(resource);
		}
	}

	void ResourceManager::CollectGarbage()
	{
		// drain 中の Destroy が新たな Release を誘発しても安全なよう、swap してから回す。
		std::vector<const Resource*> row{};
		row.swap(_deadRow);
		for (const Resource* dead : row)
		{
			Resource* resource{ const_cast<Resource*>(dead) };
			resource->_inDeadRow = false;
			if (resource->RefCount() != 0)
			{
				continue; // 再取得で復活(次の zero-ref で再度積まれる)
			}
			if (resource->_canonical)
			{
				continue; // 正本はマネージャがピンしている(参照ゼロでも生かす)
			}
			_allLive.erase(resource);
			for (auto& [token, listener] : _destroyedListeners)
			{
				listener(ResourceId{ resource->SourceGuid() }, resource->TypeId(), resource->Generation());
			}
			delete resource;
		}
	}

	// Resource::Release の実体(DLL 越境のため out-of-line。OnZeroRef へアクセスする都合で本 cpp に置く)。
	void Resource::Release() const noexcept
	{
		if (_refCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
		{
			if (_owner != nullptr)
			{
				_owner->OnZeroRef(this);
			}
			else
			{
				// マネージャ破棄後の zombie(GPU は破棄済み)。CPU 実体を自己破棄する。
				delete const_cast<Resource*>(this);
			}
		}
	}

	Resource* ResourceManager::IndexResource(std::unique_ptr<Resource> resource)
	{
		const Guid guid{ resource->SourceGuid() }; // 呼び出し側が有効 Guid を保証する
		// 同一 Guid の既存正本は detach して差し替える(旧世代は残った参照が生かす=Reload と同じ規則)。
		(void)DetachCanonical(guid);
		Resource* raw{ resource.get() };
		raw->_owner = this;      // 死亡通知先(参照ゼロ → dead row)
		raw->_canonical = true;  // 正本ピン(detach まで参照ゼロでも生きる)
		_allLive.insert(raw);
		_resources[guid] = std::move(resource);
		return raw;
	}

	void ResourceManager::IndexProcedural(std::unique_ptr<Resource> resource)
	{
		const Guid guid{ resource->SourceGuid() };
		const AssetTypeId typeId{ resource->TypeId() };
		Resource* canonical{ IndexResource(std::move(resource)) };
		// 行は依存なしの Ready(待っていたリクエスト/リスナーへもここで発火する)。
		Row& row{ GetOrCreateRow(guid) };
		++row.generation;
		canonical->SetGeneration(row.generation); // インスタンス世代スタンプ(Guid+世代=実体キー)
		row.pendingHardDeps = 0;
		row.hardDeps.clear();
		row.typeId = typeId;
		row.state = ResourceState::PayloadReady;
		row.linkPending = false; // 手続き生成は結び付けない(同じ Guid の前の正本が未結び付けのまま残した印を持ち越さない)
		SettleRow(guid, row, ResourceState::ReadyWithHardDeps);
	}

	void ResourceManager::DeclareUsage(const ResourceId& id, const AssetRefUsage usage)
	{
		if (!id.IsValid() || usage == AssetRefUsage::None)
		{
			return;
		}
		AssetRefUsage& declared{ _declaredUsage[id.value] };
		if ((declared | usage) == declared)
		{
			return;
		}
		declared = declared | usage;
		_usageDeclarationLog.emplace_back(++_usageDeclarationSequence, id.value);
		constexpr size_t kMaxLog{ 4096 };
		if (_usageDeclarationLog.size() > kMaxLog)
		{
			_usageDeclarationLog.erase(_usageDeclarationLog.begin(),
				_usageDeclarationLog.end() - static_cast<std::ptrdiff_t>(kMaxLog));
		}
	}

	AssetRefUsage ResourceManager::GetDeclaredUsage(const ResourceId& id) const
	{
		const auto it{ _declaredUsage.find(id.value) };
		return it != _declaredUsage.end() ? it->second : AssetRefUsage::None;
	}

	uint64_t ResourceManager::CollectUsageDeclarationsSince(const uint64_t sinceSequence, std::vector<Guid>& outIds) const
	{
		for (const auto& [sequence, guid] : _usageDeclarationLog)
		{
			if (sequence > sinceSequence)
			{
				outIds.push_back(guid);
			}
		}
		return _usageDeclarationSequence;
	}

	void ResourceManager::RegisterImports(const Guid& owner, const std::vector<Guid>& imports)
	{
		std::vector<Guid> recorded{};
		recorded.reserve(imports.size());
		for (const Guid& imported : imports)
		{
			if (imported.IsValid() && imported != owner)
			{
				recorded.push_back(imported);
				_dependents[imported].insert(owner);
			}
		}
		if (!recorded.empty())
		{
			_imports[owner] = std::move(recorded);
		}
	}

	void ResourceManager::RemoveImports(const Guid& owner)
	{
		const auto it{ _imports.find(owner) };
		if (it == _imports.end())
		{
			return;
		}
		for (const Guid& imported : it->second)
		{
			if (const auto dep{ _dependents.find(imported) }; dep != _dependents.end())
			{
				dep->second.erase(owner);
				if (dep->second.empty())
				{
					_dependents.erase(dep);
				}
			}
		}
		_imports.erase(it);
	}

	namespace
	{
		/** `Resource::Link` に渡す入口: 自分の Hard import のうち Ready な現世代だけを引き、引けたものを記録する。 */
		class RowLinkContext final : public ResourceLinkContext
		{
		public:
			using FindReadyFn = const Resource* (*)(const void* manager, const Guid& id);

			RowLinkContext(const void* manager, FindReadyFn findReady, const std::vector<Guid>& hardDeps)
				: _manager{ manager }, _findReady{ findReady }, _hardDeps{ hardDeps }
			{
			}

			[[nodiscard]] const Resource* FindLinked(const Guid& id) override
			{
				if (std::find(_hardDeps.begin(), _hardDeps.end(), id) == _hardDeps.end())
				{
					return nullptr; // Hard import に無い相手は引けない(揃っている保証が無い)
				}
				const Resource* resource{ _findReady(_manager, id) };
				if (resource != nullptr && std::find(_linked.begin(), _linked.end(), id) == _linked.end())
				{
					_linked.push_back(id);
				}
				return resource;
			}

			[[nodiscard]] const std::vector<Guid>& Linked() const noexcept { return _linked; }

		private:
			const void* _manager;
			FindReadyFn _findReady;
			const std::vector<Guid>& _hardDeps;
			std::vector<Guid> _linked{};
		};
	}

	bool ResourceManager::LinkRow(const Guid& id, const Row& row)
	{
		const auto it{ _resources.find(id) };
		if (it == _resources.end())
		{
			return false;
		}
		const std::vector<Guid> hardDeps{ row.hardDeps }; // Link の間に行表が変わっても安全なように写しで渡す
		RowLinkContext context{ this, [](const void* manager, const Guid& dep) -> const Resource*
			{
				const ResourceManager& self{ *static_cast<const ResourceManager*>(manager) };
				const auto depRow{ self._rows.find(dep) };
				const auto depResource{ self._resources.find(dep) };
				return depRow != self._rows.end() && depRow->second.state == ResourceState::ReadyWithHardDeps
					&& depResource != self._resources.end() ? depResource->second.get() : nullptr;
			}, hardDeps };
		if (!it->second->Link(context))
		{
			return false;
		}
		RemoveLinks(id); // 同じ正本を結び直す場合に備えて古い記録を消す
		if (!context.Linked().empty())
		{
			for (const Guid& target : context.Linked())
			{
				_linkDependents[target].insert(id);
			}
			_linkTargets[id] = context.Linked();
		}
		return true;
	}

	void ResourceManager::RemoveLinks(const Guid& owner)
	{
		const auto it{ _linkTargets.find(owner) };
		if (it == _linkTargets.end())
		{
			return;
		}
		for (const Guid& target : it->second)
		{
			if (const auto dep{ _linkDependents.find(target) }; dep != _linkDependents.end())
			{
				dep->second.erase(owner);
				if (dep->second.empty())
				{
					_linkDependents.erase(dep);
				}
			}
		}
		_linkTargets.erase(it);
	}

	std::pair<bool, AssetTypeId> ResourceManager::DetachCanonical(const Guid& id)
	{
		const auto it{ _resources.find(id) };
		if (it == _resources.end())
		{
			return { false, AssetTypeId{} };
		}
		Resource* resource{ it->second.release() }; // 所有を手放す(旧世代は残った参照が生かす=detach)
		_resources.erase(it);
		RemoveImports(id); // detach した世代の imports を逆引きから外す(stale dependent 防止)
		RemoveLinks(id);   // 結び付けも同じ
		const AssetTypeId typeId{ resource->TypeId() };
		resource->_canonical = false;
		if (resource->RefCount() == 0)
		{
			OnZeroRef(resource); // 誰も持っていなければ次の drain で回収
		}
		return { true, typeId };
	}

	//--- 構成 --------------------------------------------------------------------------------

	void ResourceManager::RegisterAssetPath(const ResourceId& assetId, std::u8string absolutePath)
	{
		const Guid& id{ assetId.value };
		_catalog.Register(id, std::move(absolutePath)); // 後着優先(エディタが再送した場合は更新)
		// negative cache 解除+**自動再キュー**。行があって失敗している=誰かが既に要求して
		// パス未登録で落ちた、なので登録が届いた時点でインフラ側が再試行する(消費者の周期
		// Prefetch や binder の関与に依存しない。ロード済み/進行中の行は触らない)。
		if (const auto it{ _rows.find(id) }; it != _rows.end()
			&& (it->second.state == ResourceState::FailedSelf || it->second.state == ResourceState::FailedDependency))
		{
			ResetRowAndQueue(id);
		}
	}

	ResourceId ResourceManager::RegisterAssetFile(const char8_t* absolutePath)
	{
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(absolutePath) };
		if (!header || !header->assetGuid.IsValid())
		{
			return ResourceId{};
		}
		RegisterAssetPath(ResourceId{ header->assetGuid }, std::u8string{ absolutePath });
		return ResourceId{ header->assetGuid };
	}

	//--- 行状態機械 --------------------------------------------------------------------------

	ResourceManager::Row& ResourceManager::GetOrCreateRow(const Guid& id)
	{
		return _rows.try_emplace(id).first->second;
	}

	ResourceState ResourceManager::GetState(const ResourceId& assetId) const
	{
		const Guid& id{ assetId.value };
		const auto it{ _rows.find(id) };
		if (it == _rows.end())
		{
			return ResourceState::Unknown;
		}
		if (it->second.state == ResourceState::Queued)
		{
			// 観測専用の Queued/Loading 区別(worker が dequeue 済みなら Loading)。
			if (const auto flight{ _async->inFlight.find(id) }; flight != _async->inFlight.end()
				&& flight->second->started.load(std::memory_order_relaxed))
			{
				return ResourceState::Loading;
			}
		}
		return it->second.state;
	}

	uint32_t ResourceManager::AddReadyListener(ResourceReadyFn listener)
	{
		const uint32_t token{ _nextListenerToken++ };
		_readyListeners.emplace_back(token, std::move(listener));
		return token;
	}

	void ResourceManager::RemoveReadyListener(uint32_t token)
	{
		std::erase_if(_readyListeners, [token](const auto& entry) { return entry.first == token; });
	}

	uint32_t ResourceManager::AddFailedListener(ResourceReadyFn listener)
	{
		const uint32_t token{ _nextListenerToken++ };
		_failedListeners.emplace_back(token, std::move(listener));
		return token;
	}

	void ResourceManager::RemoveFailedListener(uint32_t token)
	{
		std::erase_if(_failedListeners, [token](const auto& entry) { return entry.first == token; });
	}

	uint32_t ResourceManager::AddUnloadListener(ResourceReadyFn listener)
	{
		const uint32_t token{ _nextListenerToken++ };
		_unloadListeners.emplace_back(token, std::move(listener));
		return token;
	}

	void ResourceManager::RemoveUnloadListener(uint32_t token)
	{
		std::erase_if(_unloadListeners, [token](const auto& entry) { return entry.first == token; });
	}

	uint32_t ResourceManager::AddDestroyedListener(ResourceDestroyedFn listener)
	{
		const uint32_t token{ _nextListenerToken++ };
		_destroyedListeners.emplace_back(token, std::move(listener));
		return token;
	}

	void ResourceManager::RemoveDestroyedListener(uint32_t token)
	{
		std::erase_if(_destroyedListeners, [token](const auto& entry) { return entry.first == token; });
	}

	void ResourceManager::CollectHardClosure(const Guid& id, std::vector<Guid>& outClosure) const
	{
		std::vector<Guid> frontier{ id };
		while (!frontier.empty())
		{
			const Guid current{ frontier.back() };
			frontier.pop_back();
			const auto imports{ _imports.find(current) };
			if (imports == _imports.end())
			{
				continue;
			}
			for (const Guid& imported : imports->second)
			{
				if (imported != id && std::find(outClosure.begin(), outClosure.end(), imported) == outClosure.end())
				{
					outClosure.push_back(imported);
					frontier.push_back(imported);
				}
			}
		}
	}

	std::vector<ResourceManager::UnloadedEntry> ResourceManager::UnloadUnreferenced(const Span<const Guid> candidates)
	{
		std::vector<UnloadedEntry> unloaded{};
		std::vector<Guid> pending{ candidates.begin(), candidates.end() };
		// 依存元が先に外れると依存先が外せるようになる = 変化が無くなるまで繰り返す(候補の数で有界)。
		bool progressed{ true };
		while (progressed && !pending.empty())
		{
			progressed = false;
			for (size_t index{ 0 }; index < pending.size();)
			{
				const Guid id{ pending[index] };
				const auto canonical{ _resources.find(id) };
				const auto row{ _rows.find(id) };
				const bool terminal{ row != _rows.end()
					&& (row->second.state == ResourceState::ReadyWithHardDeps || row->second.state == ResourceState::FailedDependency) };
				if (canonical == _resources.end() || !terminal)
				{
					pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(index)); // 正本が無い・読み込み中 = 外さない(候補から落とす)
					continue;
				}
				const bool unused{ canonical->second->RefCount() == 0 && row->second.waiters.empty()
					&& !_dependents.contains(id) && !_linkDependents.contains(id) && !_previousGenerations.contains(id) };
				if (!unused)
				{
					++index; // 依存元が外れた後でもう一度見る
					continue;
				}
				std::vector<Guid> imports{};
				if (const auto it{ _imports.find(id) }; it != _imports.end())
				{
					imports = it->second;
				}
				const auto [detached, typeId]{ DetachCanonical(id) }; // 依存先の逆引きもここで外れる
				Row& state{ row->second };
				state.state = ResourceState::Unknown;
				++state.generation; // 走っている decode の結果は世代で捨てる
				state.pendingHardDeps = 0;
				state.hardDeps.clear();
				state.linkPending = false;
				if (detached)
				{
					unloaded.push_back(UnloadedEntry{ ResourceId{ id }, typeId });
				}
				pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(index));
				for (const Guid& imported : imports)
				{
					if (std::find(pending.begin(), pending.end(), imported) == pending.end())
					{
						pending.push_back(imported);
					}
				}
				progressed = true;
			}
		}
		for (const UnloadedEntry& entry : unloaded)
		{
			for (auto& [token, listener] : _unloadListeners)
			{
				listener(entry.id, entry.typeId);
			}
		}
		return unloaded;
	}

	void ResourceManager::QueueLoad(const Guid& id)
	{
		Row& row{ GetOrCreateRow(id) };
		if (row.state != ResourceState::Unknown)
		{
			return;
		}
		const std::u8string* path{ _catalog.FindPath(id) };
		if (path == nullptr)
		{
			// 索引未登録(RegisterAssetPath 再送で解除)。エディタの非同期 cook では登録が後着する
			// 正常系レースがあるため Warning にはしない(恒久的な未登録は消費側の stall 警告が拾う)。
			ZEN_LOG(LogResourceManager, Info,
				u8"リソースのパス未登録: {Low:x}-{High:x}(RegisterAssetPath 後着なら自動回復)",
				id.low, id.high);
			SettleRow(id, row, ResourceState::FailedSelf);
			return;
		}
		auto item{ std::make_shared<AsyncLoadState::PendingItem>() };
		item->guid = id;
		item->path = *path;
		item->rowGeneration = row.generation;
		_async->inFlight[id] = item; // Reload の再発行は最新 item で上書き(古い結果は世代で捨てる)
		{
			const std::scoped_lock lock{ _async->mutex };
			_async->queued.push_back(std::move(item));
		}
		row.state = ResourceState::Queued;
		_async->workCv.notify_all();
	}

	ResourceLoadRequestPtr ResourceManager::Load(Span<const ResourceId> ids, LoadPolicy policy)
	{
		ResourceLoadRequestPtr request{ new ResourceLoadRequest{ *this } }; // ctor は private(friend)
		request->_policy = policy;
		request->_totalCount = static_cast<uint32_t>(ids.size());

		uint32_t remaining{ 0 };
		for (const ResourceId& assetId : ids)
		{
			const Guid& id{ assetId.value };
			if (!id.IsValid())
			{
				request->_failures.emplace_back(assetId, ResourceState::FailedSelf);
				continue;
			}
			// GetOrCreateRow/QueueLoad は _rows を再ハッシュし得るため、参照は毎周取り直す。
			(void)GetOrCreateRow(id);
			if (_rows.find(id)->second.state == ResourceState::Unknown)
			{
				QueueLoad(id);
			}
			Row& row{ _rows.find(id)->second };
			switch (row.state)
			{
			case ResourceState::ReadyWithHardDeps:
				SettleWaiter(id, request, true, row.state);
				break;
			case ResourceState::PayloadReady:
				if (policy == LoadPolicy::SelfOnly && !row.linkPending) // 結び付けが要る正本は結び付けまで待たせる
				{
					SettleWaiter(id, request, true, row.state);
				}
				else
				{
					row.waiters.push_back(Row::Waiter{ request });
					++remaining;
				}
				break;
			case ResourceState::FailedSelf:
				SettleWaiter(id, request, false, row.state);
				break;
			case ResourceState::FailedDependency:
				// 自分の decode は成功している(正本あり)= SelfOnly は成功として扱う(結び付けが済んでいない正本は使えない)。
				SettleWaiter(id, request, policy == LoadPolicy::SelfOnly && !row.linkPending, row.state);
				break;
			default: // Queued / Loading
				row.waiters.push_back(Row::Waiter{ request });
				++remaining;
				break;
			}
		}
		// SettleWaiter は _remaining を触らない(未カウント段階)。ここでまとめて確定する。
		request->_remaining = remaining;
		return request;
	}

	void ResourceManager::RequestRoots(Span<const ResourceId> ids)
	{
		for (const ResourceId& assetId : ids)
		{
			const Guid& id{ assetId.value };
			if (id.IsValid())
			{
				(void)GetOrCreateRow(id);
				if (_rows.find(id)->second.state == ResourceState::Unknown)
				{
					QueueLoad(id);
				}
			}
		}
	}

	void ResourceManager::SettleWaiter(
		const Guid& id, const ResourceLoadRequestPtr& request, bool succeeded, ResourceState state)
	{
		if (succeeded)
		{
			if (const auto it{ _resources.find(id) }; it != _resources.end())
			{
				it->second->AddRef();
				request->_pins.push_back(it->second.get()); // ハンドル生存中は結果をピン
			}
		}
		else
		{
			request->_failures.emplace_back(ResourceId{ id }, state);
		}
	}

	void ResourceManager::SettleRow(const Guid& id, Row& row, ResourceState terminal)
	{
		// 結び付け: Hard 依存が揃った(Ready へ移る)直前に 1 回。成功するまで公開しない = 状態・待ち手・依存元・リスナーの
		// どれよりも先に確定させる。失敗は自分の失敗(FailedSelf。依存元は FailedDependency)。
		if (terminal == ResourceState::ReadyWithHardDeps && row.linkPending)
		{
			if (LinkRow(id, row))
			{
				row.linkPending = false;
			}
			else
			{
				ZEN_LOG(LogResourceManager, Warning,
					u8"リソースの結び付けに失敗: {Low:x}-{High:x}(依存先が想定と違う。詳細は直前のログ)", id.low, id.high);
				terminal = ResourceState::FailedSelf;
			}
		}

		// 依存失敗の伝播も即時可視化する(自分は decode 成功でも Hard 依存が失敗=利用不能)。
		// SettleRow は終端遷移でのみ呼ばれるため、行世代ごとに 1 回だけ出る(リトライではスパムしない)。
		if (terminal == ResourceState::FailedDependency && row.state != ResourceState::FailedDependency)
		{
			ZEN_LOG(LogResourceManager, Warning,
				u8"リソースが依存失敗で利用不能: {Low:x}-{High:x}(Hard 依存のロード失敗が伝播。"
				u8"原因は直前の『ロードに失敗』ログ)", id.low, id.high);
		}
		row.state = terminal;

		// ① この行の終端を待つリクエストを発火する(SelfOnly の成功は PumpLoads が PayloadReady 時点で処理済み)。
		std::vector<Row::Waiter> waiters{};
		waiters.swap(row.waiters);
		for (const Row::Waiter& waiter : waiters)
		{
			// SelfOnly は依存の失敗でも自分が使えれば成功。ただし結び付けが済んでいない正本は使えない。
			const bool succeeded{ terminal == ResourceState::ReadyWithHardDeps
				|| (terminal == ResourceState::FailedDependency && waiter.request->_policy == LoadPolicy::SelfOnly && !row.linkPending) };
			SettleWaiter(id, waiter.request, succeeded, terminal);
			if (--waiter.request->_remaining == 0 && waiter.request->_callback)
			{
				waiter.request->_callback(); // 完了発火(ゲームスレッド)
				waiter.request->_callback = nullptr;
			}
		}

		// ② 親(この行を Hard 依存に持つ行)へ伝播する。
		std::vector<Row::BackEdge> edges{};
		edges.swap(row.dependentRows);
		for (const Row::BackEdge& edge : edges)
		{
			const auto parentIt{ _rows.find(edge.parent) };
			if (parentIt == _rows.end()
				|| parentIt->second.generation != edge.parentGeneration
				|| parentIt->second.state != ResourceState::PayloadReady)
			{
				continue; // Reload 等で世代が進んだ親には届けない(誤減算防止)
			}
			Row& parent{ parentIt->second };
			if (terminal == ResourceState::ReadyWithHardDeps)
			{
				if (--parent.pendingHardDeps == 0)
				{
					SettleRow(edge.parent, parent, ResourceState::ReadyWithHardDeps);
				}
			}
			else
			{
				SettleRow(edge.parent, parent, ResourceState::FailedDependency); // 失敗は閉包へ伝播
			}
		}

		// ③' 失敗の確定をリスナーへ通知する(読み込み中の既定値で描いていた消費側を欠落の表示へ引き直す)。
		if (terminal == ResourceState::FailedSelf || terminal == ResourceState::FailedDependency)
		{
			for (const auto& [token, listener] : _failedListeners)
			{
				listener(ResourceId{ id }, row.typeId);
			}
		}

		// ③ Ready 昇格をリスナー(binder の再解決トリガ)へ通知する。新しい世代が使える = 旧世代を手放す。
		if (terminal == ResourceState::ReadyWithHardDeps)
		{
			_previousGenerations.erase(id);
			for (const auto& [token, listener] : _readyListeners)
			{
				listener(ResourceId{ id }, row.typeId);
			}

			// ④ 依存失敗の連鎖回復: この行を Hard import して FailedDependency で止まっている
			// 既ロード資産を新世代で再キューする(パス後着の再試行が末端 → 親へ伝播し、閉包全体が
			// 自然治癒する。Ready 昇格の都度なので、揃っていない親は次の Ready でまた試される)。
			// 注意: QueueLoad は _rows を再ハッシュし得るため、以降 row 参照には触らない。
			if (const auto dep{ _dependents.find(id) }; dep != _dependents.end())
			{
				const std::vector<Guid> owners{ dep->second.begin(), dep->second.end() };
				for (const Guid& owner : owners)
				{
					if (const auto ownerIt{ _rows.find(owner) }; ownerIt != _rows.end()
						&& ownerIt->second.state == ResourceState::FailedDependency)
					{
						ResetRowAndQueue(owner);
					}
				}
			}
		}
	}

	bool ResourceManager::WouldFormCycle(const Guid& from, const Guid& target) const
	{
		// Hard 循環は cook がエラーにする(本体 §4)— これはデータ破損に対するハング防止の検出。
		// 未解決辺を持つのは PayloadReady の行だけなので、その hardDeps だけを辿れば足りる。
		std::vector<Guid> stack{ from };
		std::unordered_set<Guid> visited{};
		while (!stack.empty())
		{
			const Guid current{ stack.back() };
			stack.pop_back();
			if (current == target)
			{
				return true;
			}
			if (!visited.insert(current).second)
			{
				continue;
			}
			if (const auto it{ _rows.find(current) }; it != _rows.end()
				&& it->second.state == ResourceState::PayloadReady)
			{
				for (const Guid& dep : it->second.hardDeps)
				{
					stack.push_back(dep);
				}
			}
		}
		return false;
	}

	void ResourceManager::FanOutHardDeps(const Guid& id, Row& row)
	{
		// フェーズ 1: 依存行の準備(GetOrCreateRow/QueueLoad は _rows を再ハッシュし得るため、
		// 親 row 参照へは触らずローカルに判定を溜める)。
		const std::vector<Guid> deps{ row.hardDeps };
		const uint32_t generation{ row.generation };
		struct EdgePlan final { Guid dep{}; };
		std::vector<EdgePlan> edges{};
		bool anyFailed{ false };
		for (const Guid& dep : deps)
		{
			if (!dep.IsValid() || dep == id)
			{
				continue;
			}
			(void)GetOrCreateRow(dep);
			if (_rows.find(dep)->second.state == ResourceState::Unknown)
			{
				QueueLoad(dep);
			}
			const ResourceState depState{ _rows.find(dep)->second.state };
			switch (depState)
			{
			case ResourceState::ReadyWithHardDeps:
				break; // 既に Ready=数えない
			case ResourceState::FailedSelf:
			case ResourceState::FailedDependency:
				anyFailed = true;
				break;
			case ResourceState::PayloadReady:
				if (WouldFormCycle(dep, id))
				{
					ZEN_LOG(LogResourceManager, Error,
						u8"Hard 依存の循環を検出(データ破損): {Low} → {DepLow}", id.low, dep.low);
					anyFailed = true; // 閉包を FailedDependency へ(ハングさせない)
					break;
				}
				[[fallthrough]];
			default: // Queued / Loading / PayloadReady(合流待ち)
				edges.push_back(EdgePlan{ dep });
				break;
			}
		}

		// フェーズ 2: 逆辺を張って counter を確定する(親 row は再取得)。
		for (const EdgePlan& edge : edges)
		{
			_rows.find(edge.dep)->second.dependentRows.push_back(Row::BackEdge{ id, generation });
		}
		Row& parent{ _rows.find(id)->second };
		if (anyFailed)
		{
			SettleRow(id, parent, ResourceState::FailedDependency);
		}
		else if (edges.empty())
		{
			SettleRow(id, parent, ResourceState::ReadyWithHardDeps);
		}
		else
		{
			parent.pendingHardDeps = static_cast<uint32_t>(edges.size());
		}
	}

	void ResourceManager::EvictCpuBulk(const ResourceId& assetId)
	{
		if (const auto it{ _resources.find(assetId.value) }; it != _resources.end()
			&& it->second->SupportsBulkEviction())
		{
			it->second->EvictBulk();
		}
	}

	void ResourceManager::EvictCpuBulk(const Resource& instance)
	{
		if (instance.SupportsBulkEviction())
		{
			const_cast<Resource&>(instance).EvictBulk(); // 参照は const で配られる(TResourcePtr)。bulk の出し入れは管理側の操作
		}
	}

	ResourceLoadRequestPtr ResourceManager::EnsureCpuBulk(Span<const ResourceId> ids)
	{
		ResourceLoadRequestPtr request{ new ResourceLoadRequest{ *this } };
		request->_policy = LoadPolicy::SelfOnly;
		request->_totalCount = static_cast<uint32_t>(ids.size());

		uint32_t remaining{ 0 };
		for (const ResourceId& assetId : ids)
		{
			const Guid& id{ assetId.value };
			const auto it{ _resources.find(id) };
			if (it == _resources.end())
			{
				request->_failures.emplace_back(assetId, GetState(assetId)); // 未ロード(bulk 再取得の対象外)
				continue;
			}
			if (it->second->HasBulkResident())
			{
				SettleWaiter(id, request, true, ResourceState::ReadyWithHardDeps); // 常駐済み=即成功
				continue;
			}
			if (!it->second->SupportsBulkEviction())
			{
				// bulk を自分で持たない資産(根を持つマテリアル = bulk は根)。読み直しても何も戻らないので要求自体を失敗にする
				// (呼び手は bulk の持ち主 = 根の Guid を渡す契約。MaterialInstance.md §2-4)。
				request->_failures.emplace_back(assetId, ResourceState::FailedSelf);
				continue;
			}
			if (const auto flight{ _async->bulkInFlight.find(id) }; flight != _async->bulkInFlight.end())
			{
				flight->second->bulkWaiters.push_back(request); // in-flight 共有(二重 decode しない)
				++remaining;
				continue;
			}
			const std::u8string* path{ _catalog.FindPath(id) };
			if (path == nullptr)
			{
				request->_failures.emplace_back(assetId, ResourceState::FailedSelf);
				continue;
			}
			auto item{ std::make_shared<AsyncLoadState::PendingItem>() };
			item->guid = id;
			item->path = *path;
			item->bulkRefetch = true;
			item->bulkWaiters.push_back(request);
			_async->bulkInFlight.emplace(id, item);
			{
				const std::scoped_lock lock{ _async->mutex };
				_async->queued.push_back(std::move(item));
			}
			_async->workCv.notify_all();
			++remaining;
		}
		request->_remaining = remaining;
		return request;
	}

	void ResourceManager::PumpLoads()
	{
		std::vector<std::shared_ptr<AsyncLoadState::PendingItem>> batch{};
		{
			const std::scoped_lock lock{ _async->mutex };
			batch.swap(_async->completed);
		}
		for (const std::shared_ptr<AsyncLoadState::PendingItem>& item : batch)
		{
			if (item->bulkRefetch)
			{
				// EnsureCpuBulk: 行状態は変えず、正本へ bulk を引き取らせる(正本・ピン・GPU キャッシュ不変)。
				_async->bulkInFlight.erase(item->guid);
				const auto canonicalIt{ _resources.find(item->guid) };
				const bool succeeded{ !item->failed && canonicalIt != _resources.end() };
				if (succeeded)
				{
					canonicalIt->second->AdoptBulk(*item->decoded);
				}
				for (const ResourceLoadRequestPtr& waiter : item->bulkWaiters)
				{
					SettleWaiter(item->guid, waiter, succeeded,
						succeeded ? ResourceState::ReadyWithHardDeps : ResourceState::FailedSelf);
					if (--waiter->_remaining == 0 && waiter->_callback)
					{
						waiter->_callback();
						waiter->_callback = nullptr;
					}
				}
				continue;
			}
			// 最新 item だけが inFlight に残っている(Reload の再発行が上書きする)。
			if (const auto flight{ _async->inFlight.find(item->guid) }; flight != _async->inFlight.end()
				&& flight->second.get() == item.get())
			{
				_async->inFlight.erase(flight);
			}

			const auto rowIt{ _rows.find(item->guid) };
			if (rowIt == _rows.end()
				|| rowIt->second.generation != item->rowGeneration
				|| rowIt->second.state != ResourceState::Queued)
			{
				continue; // Reload/リセットで世代が進んだ古い decode 結果は捨てる(再発行済み)
			}

			if (item->failed)
			{
				// 失敗の即時可視化(理由付き)。FailedSelf 行は再登録(RegisterAssetPath)まで再 decode
				// されない=このログは登録試行ごとに 1 回だけ出る(Prefetch リトライではスパムしない)。
				const char8_t* reason{ u8"不明" };
				switch (item->failure)
				{
				case AsyncLoadState::LoadFailure::HeaderUnreadable:
					reason = u8"ファイルが読めない/ZNAS ではない(ファイル無し・破損)"; break;
				case AsyncLoadState::LoadFailure::NoFactory:
					reason = u8"未知のアセット型(factory 未登録)"; break;
				case AsyncLoadState::LoadFailure::PayloadUnreadable:
					reason = u8"payload の読み込みに失敗(破損/切り詰め)"; break;
				case AsyncLoadState::LoadFailure::DecodeFailed:
					reason = u8"product の decode に失敗(旧 cooked の version 不一致なら再 cook/再 import 対象)"; break;
				default: break;
				}
				ZEN_LOG(LogResourceManager, Warning,
					u8"リソースのロードに失敗: {Low:x}-{High:x} 理由={Reason} path={Path}",
					item->guid.low, item->guid.high, reason, StringView{ item->path.c_str() });
				SettleRow(item->guid, rowIt->second, ResourceState::FailedSelf);
				continue;
			}

			// 正本登録+逆引き(Reload 用)を張る。
			const Guid guid{ item->decoded->SourceGuid() };
			Resource* canonical{ IndexResource(std::move(item->decoded)) };
			RegisterImports(guid, item->hardImports);
			// 参照の使われ方を宣言する(参照先のロードより前 = 参照先が Ready になった時点で消費側が要求を出せる)。
			for (const auto& import : item->importUsages)
			{
				const ResourceId importId{ import.guid };
				DeclareUsage(importId, import.usage);
				// 使われ方が宣言された Soft 参照(例: 地形レイヤーのテクスチャ)は親の Ready を待たせずに先読みする
				// (Hard は fan-out が読む。Soft は宣言があるときだけ = 閉包の外で要求だけ出す)。
				if (import.kind == AssetRefKind::Soft)
				{
					RequestRoots(Span<const ResourceId>{ &importId, 1 });
				}
			}

			// IndexResource は _rows に触らないが、規約として参照は取り直す。
			Row& row{ _rows.find(item->guid)->second };
			canonical->SetGeneration(row.generation); // インスタンス世代スタンプ(Guid+世代=実体キー)
			row.typeId = canonical->TypeId();
			row.hardDeps = item->hardImports;
			row.state = ResourceState::PayloadReady;
			row.linkPending = canonical->RequiresLink();

			// SelfOnly の waiter はこの時点で終端(成功)。WithHardDeps は合流待ちで残す。
			// 結び付けが要る正本は、結び付けの成功まで SelfOnly も待たせる(半完成を見せない)。
			std::vector<Row::Waiter> keep{};
			std::vector<Row::Waiter> settled{};
			for (Row::Waiter& waiter : row.waiters)
			{
				(waiter.request->_policy == LoadPolicy::SelfOnly && !row.linkPending ? settled : keep).push_back(std::move(waiter));
			}
			row.waiters = std::move(keep);
			for (const Row::Waiter& waiter : settled)
			{
				SettleWaiter(item->guid, waiter.request, true, ResourceState::PayloadReady);
				if (--waiter.request->_remaining == 0 && waiter.request->_callback)
				{
					waiter.request->_callback();
					waiter.request->_callback = nullptr;
				}
			}

			// Hard 閉包の合流(fan-out)。0 依存なら即 Ready。
			FanOutHardDeps(item->guid, _rows.find(item->guid)->second);
		}
	}

	std::vector<ResourceManager::ReloadedEntry> ResourceManager::Reload(const ResourceId& assetId)
	{
		const Guid& id{ assetId.value };
		if (!id.IsValid())
		{
			return {};
		}

		// ① 対象と、それを import する全ロード済み正本を detach する(逆引きは detach で巻き戻る)。
		//    Ready だった正本は「旧世代」として保持し、新しい世代が Hard 閉包ごと Ready になるまで TryGet が返す
		//    (再ロード中に消費側が既定値へ落ちない。新しい世代が失敗したら旧世代のまま)。
		std::vector<ReloadedEntry> entries{};
		KeepPreviousGeneration(id);
		if (const auto [detached, typeId]{ DetachCanonical(id) }; detached)
		{
			entries.push_back(ReloadedEntry{ assetId, typeId });
		}
		if (const auto it{ _dependents.find(id) }; it != _dependents.end())
		{
			// DetachCanonical が逆引き索引を書き換えるため、対象を先にコピーしてから外す。
			const std::vector<Guid> owners{ it->second.begin(), it->second.end() };
			for (const Guid& owner : owners)
			{
				KeepPreviousGeneration(owner);
				if (const auto [detached, typeId]{ DetachCanonical(owner) }; detached)
				{
					entries.push_back(ReloadedEntry{ ResourceId{ owner }, typeId });
				}
			}
		}
		// ①' 結び付けの逆引きを**推移的に**たどる: 読み直す資産に結び付いた(ピンで持つ)資産も読み直さないと旧世代を持ち続ける
		//     (例: テクスチャ T → それを import する根のマテリアル → 根に結び付いたマテリアルインスタンス)。
		//     Hard import だけの依存元(Guid しか持たない。メッシュ → マテリアル等)へは広げない。MaterialInstance.md §2-3。
		{
			std::unordered_set<Guid> visited{ id };
			std::vector<Guid> frontier{ id };
			for (const ReloadedEntry& entry : entries)
			{
				if (visited.insert(entry.id.value).second)
				{
					frontier.push_back(entry.id.value);
				}
			}
			while (!frontier.empty())
			{
				const Guid target{ frontier.back() };
				frontier.pop_back();
				const auto linked{ _linkDependents.find(target) };
				if (linked == _linkDependents.end())
				{
					continue;
				}
				const std::vector<Guid> owners{ linked->second.begin(), linked->second.end() }; // detach が索引を書き換える
				for (const Guid& owner : owners)
				{
					if (!visited.insert(owner).second)
					{
						continue;
					}
					frontier.push_back(owner);
					KeepPreviousGeneration(owner);
					if (const auto [detached, typeId]{ DetachCanonical(owner) }; detached)
					{
						entries.push_back(ReloadedEntry{ ResourceId{ owner }, typeId });
					}
				}
			}
		}

		// ② 行をリセットし、新世代の再ロードをキューへ積む(対象自身は未ロードでも再試行を積む=
		//    negative cache 解除+パス後着の再解決)。待機中リクエスト/親逆辺は行に残り、新世代の
		//    終端で発火する。世代番号で古い decode 結果・古い逆辺の誤減算を防ぐ。
		ResetRowAndQueue(id);
		for (const ReloadedEntry& entry : entries)
		{
			if (entry.id.value != id)
			{
				ResetRowAndQueue(entry.id.value);
			}
		}
		return entries;
	}

	void ResourceManager::KeepPreviousGeneration(const Guid& id)
	{
		// 既に旧世代を保持している(再ロードの途中でもう一度再ロード)なら、使えると分かっている方を残す。
		if (_previousGenerations.contains(id))
		{
			return;
		}
		const auto row{ _rows.find(id) };
		const auto canonical{ _resources.find(id) };
		if (row == _rows.end() || row->second.state != ResourceState::ReadyWithHardDeps || canonical == _resources.end())
		{
			return;
		}
		_previousGenerations.emplace(id, TResourcePtr<Resource>{ canonical->second.get() });
	}

	void ResourceManager::ResetRowAndQueue(const Guid& id)
	{
		Row& row{ GetOrCreateRow(id) };
		row.state = ResourceState::Unknown;
		++row.generation;
		row.pendingHardDeps = 0;
		row.hardDeps.clear();
		// 新しい世代の decode で決め直す。ただし正本が残っている(失敗行の再試行 = detach していない)なら、その正本が
		// 結び付け済みでない限り隠したままにする(再試行の間に未結び付けの正本を SelfOnly で返さない)。
		if (!_resources.contains(id))
		{
			row.linkPending = false;
		}
		QueueLoad(id);
	}

	void ResourceManager::WaitForRequest(const ResourceLoadRequest& request)
	{
		// ゲームスレッド専用: 状態遷移(Pump)は本スレッドの仕事のため、ここで自前ポンプする。
		while (!request.IsComplete())
		{
			PumpLoads();
			if (request.IsComplete())
			{
				return;
			}
			std::unique_lock lock{ _async->mutex };
			_async->doneCv.wait(lock, [&] { return _async->stop || !_async->completed.empty(); });
			if (_async->stop)
			{
				return;
			}
		}
	}

	void ResourceLoadRequest::Wait()
	{
		_owner->WaitForRequest(*this);
	}
}
