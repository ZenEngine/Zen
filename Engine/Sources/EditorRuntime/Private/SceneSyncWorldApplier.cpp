#include "SceneSyncWorldApplier.h"

#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/ComponentValues.h> // 値を読む唯一の入口(cooked 実体化と共通)
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h> // ホットリロードのプレビュー通知
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>

#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneSyncApplier, Info, All);

		/** その型の最初の 1 個(個体 id を持たない旧送信側だけが使う)。 */
		[[nodiscard]] EntityComponent* FindFirstOfClass(Entity& entity, const ComponentClass& componentClass)
		{
			EntityComponent* found{ nullptr };
			entity.ForEachComponent([&](EntityComponent& component)
				{
					if (found == nullptr && ComponentClassOf(component) == componentClass)
					{
						found = &component;
					}
				});
			return found;
		}
	}

	SceneSyncWorldApplier::SceneSyncWorldApplier(World& world, ResourceManager& resources, RenderSceneBinder* renderBinding)
		: _world{ world }
		, _resources{ resources }
		, _renderBinding{ renderBinding }
	{
	}

	void SceneSyncWorldApplier::RegisterAssetPath(const Guid& asset, const std::u8string_view absolutePath)
	{
		if (absolutePath.empty())
		{
			return;
		}
		_resources.RegisterAssetPath(ResourceId{ asset }, std::u8string{ absolutePath });
		ZEN_LOG(LogSceneSyncApplier, Info, u8"RegisterAssetPath: {GuidLow}", asset.low);
		// 型別の無効化・再解決(ホットリロード/後着依存/未解決再試行)は binder の単一入口に集約。
		if (_renderBinding != nullptr)
		{
			_renderBinding->OnAssetPathRegistered(asset);
		}
		// プレビューワールドはメイン binder のリロード経路の外にいる(表示中メッシュが旧世代を
		// 掴んだままコリジョン等が stale になる)ため、表示中セッションへ再解決を通知する。
		if (PreviewSessionSubsystem* preview{ PreviewSessionSubsystem::GetActive() })
		{
			preview->NotifyAssetReloaded(asset);
		}
	}

	void SceneSyncWorldApplier::BeginLoad()
	{
		// binding の解放を World 破棄より**先**に行う(消えた entity を key にした handle を残さない)。
		if (_renderBinding != nullptr)
		{
			_renderBinding->Reset();
		}
		const std::vector<EntityHandle> roots{ _world.Roots() };
		for (const EntityHandle root : roots)
		{
			_world.DestroyEntityImmediate(root);
		}
		_toNative.clear();
		_toEditor.clear();
		_componentToNative.clear();
		// スナップショットの間に取り付くスクリプトは、値の適用までで止める(ライフサイクルは EndLoad でまとめて)=
		// 初期化コードに「参照先がまだ届いていない途中の状態」を見せない。
		_world.BeginAttachBatch();
		_inLoadBatch = true;
	}

	void SceneSyncWorldApplier::EndLoad()
	{
		if (_inLoadBatch)
		{
			_inLoadBatch = false;
			_world.EndAttachBatch();
		}
	}

	void SceneSyncWorldApplier::Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name, const bool visible)
	{
		// Entity を作る入口は World::CreateEntity 1 つ(cooked の実体化・World の複製と同じ)。親が未着 / ルートは末尾へ(index は使わない)。
		EntitySpawnDesc spawn{};
		spawn.name = std::move(name);
		if (parent != 0)
		{
			if (const auto it{ _toNative.find(parent) }; it != _toNative.end())
			{
				spawn.parent = it->second;
				spawn.index = index;
			}
		}
		spawn.visible = visible;
		spawn.hasStableKey = true; // 安定キー = エディタのセッション id(scene.dump の Id と同じ)
		spawn.stableKeyKind = Entity::StableKeyKind::Level;
		spawn.stableKey = id;
		const EntityHandle nativeId{ _world.CreateEntity(spawn) };
		_toNative[id] = nativeId;
		_toEditor[Raw(nativeId)] = id;
		// component は後続の AttachComponent が付けてマークする(Spawn 時点では描画物なし)。
	}

	void SceneSyncWorldApplier::SetVisibility(uint64_t id, const bool visible, const bool editorHidden)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}
		// 導出(階層 AND)と変更リスト積みは World が行い、描画は binder の flush が追従する。
		_world.SetVisible(it->second, visible);
		_world.SetEditorHidden(it->second, editorHidden);
	}

	void SceneSyncWorldApplier::Destroy(uint64_t id)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}

		const EntityHandle nativeRoot{ it->second };
		EraseSubtreeFromMaps(nativeRoot); // subtree の各 entity で binding も解放する
		_world.DestroyEntityImmediate(nativeRoot);
	}

	void SceneSyncWorldApplier::Rename(uint64_t id, std::string name)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}

		if (Entity* entity{ _world.GetEntity(it->second) })
		{
			entity->SetName(std::move(name));
		}
	}

	void SceneSyncWorldApplier::Reparent(uint64_t id, uint64_t parent, int32_t index)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}

		EntityHandle nativeParent{};
		if (parent != 0)
		{
			const auto parentIt{ _toNative.find(parent) };
			if (parentIt != _toNative.end())
			{
				nativeParent = parentIt->second;
			}
		}
		// 親が変わると world transform(階層合成)が変わる。World::SetParent が変更リストへ積み、
		// binder の PreRender flush がサブツリーを再同期する(SyncEntity は子孫へ再帰)。
		_world.SetParent(it->second, nativeParent, index);
	}

	// エディタの ComponentInstance を具現化する。作るのは Entity::CreateComponent(型名。native / スクリプトのアンカー)、
	// 値を読むのは ReadComponentValues(cooked 実体化と同じ入口)。この経路に固有なのは「個体の特定」(エディタのコンポーネント
	// id → 対応表)と参照の id(エディタのセッション id)だけ。壊れた payload は無視(スキーマずれに寛容)。
	void SceneSyncWorldApplier::AttachComponent(
		uint64_t id, const std::string& typeName, Span<const std::byte> blob, uint64_t componentId)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}
		Entity* entity{ _world.GetEntity(it->second) };
		if (entity == nullptr)
		{
			return;
		}
		const ComponentClass componentClass{ FindComponentClass(
			StringView{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() }) };

		// 個体の特定: エディタのコンポーネント id → 対応表のハンドル。「この Entity に付いたまま・同じ型名」のときだけ同じ個体
		// (型が変わっていたら別の個体 = 新しく作る)。id を持たない旧送信側(0)だけが型名で最初の 1 個へ upsert する。
		EntityComponent* component{ nullptr };
		if (componentId != 0)
		{
			if (const auto found{ _componentToNative.find(componentId) }; found != _componentToNative.end())
			{
				EntityComponent* candidate{ found->second.Resolve(_world) };
				if (candidate != nullptr && candidate->GetComponentHandle().owner == it->second && ComponentClassOf(*candidate) == componentClass)
				{
					component = candidate;
				}
			}
		}
		else
		{
			component = FindFirstOfClass(*entity, componentClass);
		}
		if (component == nullptr)
		{
			component = entity->CreateComponent(componentClass);
			if (component == nullptr)
			{
				return; // DisallowMultiple の衝突(実型違い)。CreateComponent が Warning を出している
			}
		}
		// 対応表への登録は値を読む前(値の中の自分を指す参照も引ける)。
		if (componentId != 0)
		{
			_componentToNative[componentId] = component->GetComponentHandle();
		}
		// 値はライブ World なので資産のルート要求も出す。参照の相手が未着なら無効ハンドル = エディタが後で参照元を送り直す。
		const EditorIdRefs refs{ *this };
		(void)ReadComponentValues(component, component->GetTypeInfo(), blob, ComponentValueSource{ &refs, &_resources });
	}

	// エンティティからコンポーネントを取り除く(native もスクリプトのアンカーも同じ: 破棄 → WorldObserver が binding / managed を外す)。
	void SceneSyncWorldApplier::DetachComponent(uint64_t id, const std::string& typeName, const uint64_t componentId)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}
		Entity* entity{ _world.GetEntity(it->second) };
		if (entity == nullptr)
		{
			return;
		}
		if (componentId != 0)
		{
			// 対応表に居ない id = もう居ない(または届いていない)個体。型で代わりを探して別の個体を消さない。
			if (const auto found{ _componentToNative.find(componentId) }; found != _componentToNative.end())
			{
				entity->DestroyComponentImmediate(found->second); // 別の Entity の個体なら何もしない
				_componentToNative.erase(found);
			}
			return;
		}
		const ComponentClass componentClass{ FindComponentClass(
			StringView{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() }) };
		if (EntityComponent* first{ FindFirstOfClass(*entity, componentClass) })
		{
			entity->DestroyComponentImmediate(first->GetComponentHandle());
		}
	}

	// 完成通知: cooked 実体化(PrefabInstantiator)と同じく、コンポーネントが揃った後に 1 回。
	// 物理/アニメーション/描画の WorldObserver がここで結線する(エディタ World も実行 World と同じ契約)。
	void SceneSyncWorldApplier::EntityReady(uint64_t id)
	{
		const auto it{ _toNative.find(id) };
		if (it != _toNative.end())
		{
			_world.NotifyEntityReady(it->second);
		}
	}

	void SceneSyncWorldApplier::EraseSubtreeFromMaps(EntityHandle native)
	{
		if (const Entity* entity{ _world.GetEntity(native) })
		{
			const std::vector<EntityHandle> children{ entity->GetChildren() };
			for (const EntityHandle child : children)
			{
				EraseSubtreeFromMaps(child);
			}
		}

		// 描画 binding / managed スクリプトの後始末はここではしない: 後続の World::DestroyEntity が
		// WorldObserver(binder / ScriptComponentSink)へ通知する=直接破棄と同じ単一経路。

		const auto editorIt{ _toEditor.find(Raw(native)) };
		if (editorIt != _toEditor.end())
		{
			_toNative.erase(editorIt->second);
			_toEditor.erase(editorIt);
		}
	}

	EntityHandle SceneSyncWorldApplier::EditorIdRefs::FindEntity(const uint64_t entityId) const
	{
		const auto it{ _owner._toNative.find(entityId) };
		return it != _owner._toNative.end() ? it->second : EntityHandle{};
	}

	ComponentHandle SceneSyncWorldApplier::EditorIdRefs::FindComponent(uint64_t /*entityId*/, const uint64_t componentId) const
	{
		const auto it{ _owner._componentToNative.find(componentId) };
		return it != _owner._componentToNative.end() ? it->second : ComponentHandle{};
	}

	uint64_t SceneSyncWorldApplier::Raw(EntityHandle id)
	{
		return static_cast<uint64_t>(id);
	}

	uint64_t SceneSyncWorldApplier::ToNativeRaw(uint64_t editorId) const
	{
		const auto it{ _toNative.find(editorId) };
		return it != _toNative.end() ? Raw(it->second) : 0;
	}

	uint64_t SceneSyncWorldApplier::ToEditorId(uint64_t nativeRaw) const
	{
		const auto it{ _toEditor.find(nativeRaw) };
		return it != _toEditor.end() ? it->second : 0;
	}

	uint64_t SceneSyncWorldApplier::ToEditorComponentId(const ComponentHandle component) const
	{
		// 逆引き表は持たない: 呼ぶのはビューポート編集の送信(ドラッグの開始/確定と間引いたライブ)だけで、走査で足りる。
		// 失効したハンドルは serial が再利用されないので誤って一致しない。
		if (!component.IsValid())
		{
			return 0;
		}
		for (const auto& [editorId, handle] : _componentToNative)
		{
			if (handle == component)
			{
				return editorId;
			}
		}
		return 0;
	}
}
