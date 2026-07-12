#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnAsset/AssetFile.h>
#include <condition_variable>
#include <deque>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace zen
{
	/**
	* 非同期ロードの実行状態(ローダスレッド一式)。ファイル IO はブロッキングのため TaskSystem の
	* worker には投げない(フレーム内 ParallelFor の worker を占有してしまう)= **専用スレッド 1 本**。
	* decode(ファイル読み+Serialize)は device 非依存で worker 安全(Resource.h の設計どおり)。
	* レジストリ(正本/索引)への書き込みはゲームスレッドの DrainCompletedLoads のみ=ロック不要。
	*/
	struct ResourceManager::AsyncLoadState final
	{
		struct PendingItem final
		{
			// 発行時(ゲームスレッド)に確定する入力。以後 worker は読むだけ。
			Guid guid{};
			std::u8string path{};
			// decode 出力。worker が書き、completed キュー経由でゲームスレッドが読む(mutex が順序を作る)。
			std::unique_ptr<Resource> decoded{};
			std::vector<Guid> imports{};
			bool failed{ false };
			// このアイテムを待つリクエスト。発行/適用ともゲームスレッド=ロック不要。
			std::vector<ResourceLoadRequestPtr> waiters{};
		};

		std::mutex mutex{};               // queued / completed / stop を守る
		std::condition_variable workCv{}; // worker の起床(投入/停止)
		std::condition_variable doneCv{}; // Wait() の完了到着待ち
		std::deque<std::shared_ptr<PendingItem>> queued{};
		std::vector<std::shared_ptr<PendingItem>> completed{};
		bool stop{ false };
		// ゲームスレッド専用: 発行済み(未適用)の guid → item。重複 decode 防止+リクエスト共有。
		std::unordered_map<Guid, std::shared_ptr<PendingItem>> inFlight{};
		std::thread thread{};
	};

	ResourceManager::ResourceManager()
		: _async{ std::make_unique<AsyncLoadState>() }
	{
		_async->thread = std::thread([this]
			{
				AsyncLoadState& async{ *_async };
				for (;;)
				{
					std::shared_ptr<AsyncLoadState::PendingItem> item{};
					{
						std::unique_lock lock{ async.mutex };
						async.workCv.wait(lock, [&] { return async.stop || !async.queued.empty(); });
						if (async.stop)
						{
							return;
						}
						item = std::move(async.queued.front());
						async.queued.pop_front();
					}

					// decode: ヘッダ→factory→payload→Serialize(同期ロードと同じ手順の worker 版)。
					// レジストリには触らない(適用はゲームスレッドの DrainCompletedLoads)。
					const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(item->path.c_str()) };
					ResourceFactoryFn factory{ nullptr };
					if (header)
					{
						const std::scoped_lock factoryLock{ _factoryMutex };
						if (const auto it{ _factories.find(header->assetTypeId) }; it != _factories.end())
						{
							factory = it->second;
						}
					}
					std::unique_ptr<Resource> resource{ factory != nullptr ? factory() : nullptr };
					std::vector<std::byte> payload{};
					if (resource && ReadAssetPayload(item->path.c_str(), *header, payload))
					{
						resource->SetSourceGuid(header->assetGuid.IsValid() ? header->assetGuid : item->guid);
						const ResourceLoadContext loadCtx{
							Span<const std::byte>{ payload.data(), payload.size() }, *header, item->path.c_str() };
						if (resource->Serialize(loadCtx))
						{
							item->decoded = std::move(resource);
							item->imports = header->imports;
						}
					}
					item->failed = (item->decoded == nullptr);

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

		// 浮遊(detach 済み)の参照ゼロを先に回収してから畳む。
		DrainDeadResources();

		// owner を外す。以後に参照が残る Resource は zombie となり、最後の Release が CPU 実体を delete する
		// (World のコンポーネントが本マネージャより長生きする Shutdown 順への耐性)。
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
		// 浮遊で参照ありのものは owner=null 化済み → 最後の Release が delete する(ここでは触らない)。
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

	void ResourceManager::DrainDeadResources()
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
		const Guid guid{ resource->SourceGuid() }; // 呼び出し側(Load/Add)が有効 Guid を保証する
		// 同一 Guid の既存正本は detach して差し替える(旧世代は残った参照が生かす=Invalidate と同じ規則)。
		if (_resources.contains(guid))
		{
			(void)Invalidate(guid);
		}
		Resource* raw{ resource.get() };
		raw->_owner = this;      // 死亡通知先(参照ゼロ → dead row)
		raw->_canonical = true;  // 正本ピン(Invalidate まで参照ゼロでも生きる)
		_allLive.insert(raw);
		_resources[guid] = std::move(resource);
		return raw;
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

	const Resource* ResourceManager::LoadResource(const char8_t* path)
	{
		std::u8string key{ path };
		// path 索引 → 正本(header 再読なしのキャッシュ命中)。索引にあっても正本が Invalidate 済みなら
		// 下の再ロードへ落ちる(索引は同じファイルを指す限り有効なので消さない)。
		if (const auto pathIt{ _pathIndex.find(key) }; pathIt != _pathIndex.end())
		{
			if (const auto it{ _resources.find(pathIt->second) }; it != _resources.end())
			{
				return it->second.get(); // キャッシュ命中=共有
			}
		}

		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header)
		{
			return nullptr;
		}
		// identity は header の Guid(cooked が持たない異常系はセッション内の合成 identity で所有)。
		const Guid guid{ header->assetGuid.IsValid() ? header->assetGuid : Guid::Generate() };
		// 別 path 経由/Invalidate 後の再解決: Guid でも命中確認(同一アセットの複製 path は正本を共有)。
		if (const auto it{ _resources.find(guid) }; it != _resources.end())
		{
			_pathIndex[std::move(key)] = guid;
			return it->second.get();
		}
		ResourceFactoryFn factory{ nullptr };
		{
			const std::scoped_lock lock{ _factoryMutex }; // ローダスレッドの decode と並行し得る
			if (const auto it{ _factories.find(header->assetTypeId) }; it != _factories.end())
			{
				factory = it->second;
			}
		}
		if (factory == nullptr)
		{
			return nullptr; // 汎用 Load 未対応の型
		}
		std::unique_ptr<Resource> resource{ factory() };
		if (!resource)
		{
			return nullptr;
		}
		resource->SetSourceGuid(guid);

		// ⓪ Imports(コンテナ宣言の被参照アセット)を先に自動ロードする。これによりブリッジ層の
		//    参照解決(material→texture の SRV 焼き込み等)がロード済み正本にヒットする。パス未登録の依存は
		//    失敗するだけで続行し、後着の RegisterAssetPath 時に参照元ごと再解決される(DetachDependents 経路)。
		for (const Guid& importGuid : header->imports)
		{
			if (importGuid.IsValid() && importGuid != guid)
			{
				(void)LoadResourceByGuid(importGuid);
			}
		}

		// ① Serialize: cooked payload → CPU データ復元(device 非依存)。payload は小さいメタ(bulk は各 Resource が読む)。
		std::vector<std::byte> payload{};
		if (!ReadAssetPayload(path, *header, payload))
		{
			return nullptr; // payload 読み失敗(切り詰め/IO エラー)。空 payload で Serialize へ進まない
		}
		const ResourceLoadContext loadCtx{ Span<const std::byte>{ payload.data(), payload.size() }, *header, path };
		if (!resource->Serialize(loadCtx))
		{
			return nullptr; // 復号失敗(壊れ/非対応)
		}

		Resource* raw{ IndexResource(std::move(resource)) };
		RegisterImports(guid, header->imports); // 逆引き(DetachDependents)は成功ロードにのみ張る
		_pathIndex[std::move(key)] = guid;
		return raw;
	}

	ResourceManager::InvalidateResult ResourceManager::Invalidate(const Guid& guid)
	{
		_failedGuidLoads.erase(guid); // 未登録でも negative cache は解除(再試行を許す)
		const auto it{ _resources.find(guid) };
		if (it == _resources.end())
		{
			return {};
		}
		Resource* resource{ it->second.release() }; // 所有を手放す(旧世代は残った参照が生かす=detach)
		_resources.erase(it);
		RemoveImports(guid); // detach した世代の imports を逆引きから外す(stale dependent 防止)
		const uint32_t typeId{ resource->TypeId() };
		resource->_canonical = false;
		if (resource->RefCount() == 0)
		{
			OnZeroRef(resource); // 誰も持っていなければ次の drain で回収
		}
		return InvalidateResult{ true, typeId };
	}

	std::vector<ResourceManager::DetachedDependent> ResourceManager::DetachDependents(const Guid& guid)
	{
		if (!guid.IsValid())
		{
			return {};
		}
		const auto it{ _dependents.find(guid) };
		if (it == _dependents.end())
		{
			return {};
		}
		// Invalidate が逆引き索引を書き換えるため、対象を先にコピーしてから外す。
		const std::vector<Guid> owners{ it->second.begin(), it->second.end() };
		std::vector<DetachedDependent> detached{};
		detached.reserve(owners.size());
		for (const Guid& owner : owners)
		{
			if (const InvalidateResult result{ Invalidate(owner) }; result.detached)
			{
				detached.push_back(DetachedDependent{ owner, result.typeId });
			}
		}
		return detached;
	}

	void ResourceManager::RegisterGuidPath(const Guid& guid, std::u8string absolutePath)
	{
		_catalog.Register(guid, std::move(absolutePath)); // 後着優先(エディタが再送した場合は更新)
		_failedGuidLoads.erase(guid);                     // パス更新でロード失敗の negative cache を解除
	}

	ResourceLoadRequestPtr ResourceManager::RequestLoad(Span<const Guid> guids)
	{
		ResourceLoadRequestPtr request{ new ResourceLoadRequest{ *this } }; // ctor は private(friend)
		uint32_t pending{ 0 };
		bool queuedAny{ false };
		for (const Guid& guid : guids)
		{
			if (!guid.IsValid())
			{
				request->_failures.fetch_add(1, std::memory_order_relaxed);
				continue;
			}
			if (const auto it{ _resources.find(guid) }; it != _resources.end())
			{
				it->second->AddRef();
				request->_pins.push_back(it->second.get()); // ロード済みは即ピン(終端)
				continue;
			}
			if (const auto inFlightIt{ _async->inFlight.find(guid) }; inFlightIt != _async->inFlight.end())
			{
				inFlightIt->second->waiters.push_back(request); // in-flight 共有(二重 decode しない)
				++pending;
				continue;
			}
			const std::u8string* path{ _catalog.FindPath(guid) };
			if (path == nullptr || _failedGuidLoads.contains(guid))
			{
				request->_failures.fetch_add(1, std::memory_order_relaxed); // カタログ未登録/直近失敗
				continue;
			}
			auto item{ std::make_shared<AsyncLoadState::PendingItem>() };
			item->guid = guid;
			item->path = *path;
			item->waiters.push_back(request);
			_async->inFlight.emplace(guid, item);
			{
				const std::scoped_lock lock{ _async->mutex };
				_async->queued.push_back(std::move(item));
			}
			queuedAny = true;
			++pending;
		}
		// waiters の消費(Drain)は本スレッドの仕事なので、store 前に完了が横入りすることはない。
		request->_remaining.store(pending, std::memory_order_release);
		if (queuedAny)
		{
			_async->workCv.notify_all();
		}
		return request;
	}

	void ResourceManager::DrainCompletedLoads()
	{
		std::vector<std::shared_ptr<AsyncLoadState::PendingItem>> batch{};
		{
			const std::scoped_lock lock{ _async->mutex };
			batch.swap(_async->completed);
		}
		for (const std::shared_ptr<AsyncLoadState::PendingItem>& item : batch)
		{
			_async->inFlight.erase(item->guid);

			const Resource* canonical{ nullptr };
			if (!item->failed)
			{
				if (const auto it{ _resources.find(item->decoded->SourceGuid()) }; it != _resources.end())
				{
					canonical = it->second.get(); // 先着正本優先(同期ロードと競合した decode 結果は捨てる)
					item->decoded.reset();
				}
				else
				{
					const Guid guid{ item->decoded->SourceGuid() };
					canonical = IndexResource(std::move(item->decoded));
					RegisterImports(guid, item->imports);
					_pathIndex[item->path] = guid;
					// imports の後続ロード(waiter なし)。同期 preload と違いフレームをヒッチさせない。
					for (const Guid& imported : item->imports)
					{
						if (imported.IsValid() && imported != guid)
						{
							QueueInternalLoad(imported);
						}
					}
				}
			}
			else
			{
				_failedGuidLoads.insert(item->guid); // RegisterGuidPath 再送/Invalidate で解除
			}

			for (const ResourceLoadRequestPtr& waiter : item->waiters)
			{
				if (canonical != nullptr)
				{
					canonical->AddRef();
					waiter->_pins.push_back(canonical);
				}
				else
				{
					waiter->_failures.fetch_add(1, std::memory_order_relaxed);
				}
				if (waiter->_remaining.fetch_sub(1, std::memory_order_acq_rel) == 1 && waiter->_callback)
				{
					waiter->_callback(); // 完了発火(ゲームスレッド)
					waiter->_callback = nullptr;
				}
			}
			item->waiters.clear();
		}
	}

	void ResourceManager::QueueInternalLoad(const Guid& guid)
	{
		if (!guid.IsValid() || _resources.contains(guid) || _failedGuidLoads.contains(guid)
			|| _async->inFlight.contains(guid))
		{
			return;
		}
		const std::u8string* path{ _catalog.FindPath(guid) };
		if (path == nullptr)
		{
			return; // パス未登録は後着時の DetachDependents 経路に任せる
		}
		auto item{ std::make_shared<AsyncLoadState::PendingItem>() };
		item->guid = guid;
		item->path = *path;
		_async->inFlight.emplace(guid, item);
		{
			const std::scoped_lock lock{ _async->mutex };
			_async->queued.push_back(std::move(item));
		}
		_async->workCv.notify_all();
	}

	void ResourceManager::WaitForRequest(const ResourceLoadRequest& request)
	{
		// ゲームスレッド専用: 完了適用(Drain)は本スレッドの仕事のため、ここで自前ポンプする。
		while (!request.IsComplete())
		{
			DrainCompletedLoads();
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

	const Resource* ResourceManager::LoadResourceByGuid(const Guid& guid)
	{
		// ① 正本(2段キャッシュの上段)。
		if (const auto it{ _resources.find(guid) }; it != _resources.end())
		{
			return it->second.get();
		}
		// ロード失敗の negative cache(毎フレーム収集からの再試行でディスクを叩き続けない)。
		if (_failedGuidLoads.contains(guid))
		{
			return nullptr;
		}
		// ② カタログ登録済みパス → 通常ロード(path 索引+正本に載る)。
		if (const std::u8string* path{ _catalog.FindPath(guid) })
		{
			const Resource* resource{ LoadResource(path->c_str()) };
			if (resource == nullptr)
			{
				_failedGuidLoads.insert(guid); // 壊れ/型不一致。RegisterGuidPath の再登録で解除
			}
			return resource;
		}
		return nullptr;
	}
}
