#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h> // 構造変更(component 追加/削除)の観測者への通知点
#include <ZnEngine/Components/ScriptComponent.h> // CreateComponent(スクリプト型) = アンカー
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <atomic>
#include <string>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEntity, Info, All);

		// ComponentHandle の採番(プロセス内ユニーク・単調増加=再利用されない)。
		// atomic: World 未所属の Entity は World の単一書き手契約の外にあり、ワーカーで組み立てられ得る
		// (Docs/Design/EntityLifecycle.md)。採番だけはどのスレッドから呼ばれても一意でなければならない。
		std::atomic<uint64_t> g_nextComponentHandle{ 1 };

		[[nodiscard]] bool HasComponentOfType(Entity& entity, const TypeInfo& type)
		{
			bool found{ false };
			entity.ForEachComponent([&](EntityComponent& component)
				{
					if (!found && component.GetTypeInfo().IsChildOf(type))
					{
						found = true;
					}
				});
			return found;
		}

		/**
		* 型(基底含む)の ZNCLASS(RequireComponent = X) を集約し、不足分を先に自動追加する。
		* 依存の依存も再帰で解決される(自動追加も AddComponent を通るため)。
		* 宣言グラフの非循環・型名の実在は **HeaderTool が生成時に検証済み**(静的性質はビルドで落とす)
		* ——ここは検証済み DAG を辿るだけなので実行時ガードを持たない。
		*/
		void ResolveRequiredComponents(Entity& entity, const TypeInfo& componentType)
		{
			for (const TypeInfo* current{ &componentType }; current != nullptr; current = current->GetSuper())
			{
				for (const uint32_t requiredTypeId : current->GetRequiredComponents())
				{
					const TypeInfo* required{ TypeRegistry::Get().FindByTypeId(requiredTypeId) };
					if (required == nullptr)
					{
						continue; // 型のモジュールが未ロードの構成のみ(タイポは HeaderTool が弾く)
					}
					if (!HasComponentOfType(entity, *required))
					{
						entity.CreateComponent(required); // 内部の AddComponent が孫依存を解決する
					}
				}
			}
		}
	}

	ComponentClass FindComponentClass(const StringView typeName)
	{
		if (typeName.IsEmpty())
		{
			return ComponentClass{};
		}
		if (const TypeInfo* const native{ TypeRegistry::Get().FindByName(typeName) })
		{
			return ComponentClass{ native };
		}
		return ComponentClass::Script(typeName);
	}

	ComponentClass ComponentClassOf(const EntityComponent& component)
	{
		if (const ScriptComponent* script{ Cast<const ScriptComponent>(&component) })
		{
			return ComponentClass::Script(StringView{ script->GetScriptType().data(), script->GetScriptType().size() });
		}
		return ComponentClass{ &component.GetTypeInfo() };
	}

	EntityComponent* Entity::CreateComponent(const ComponentClass& componentClass)
	{
		if (componentClass.IsScript())
		{
			// managed のスクリプト型 = アンカー(ScriptComponent)。型が入ってから追加の通知(OnComponentAdded)を出す。
			auto* anchor{ new ScriptComponent() };
			anchor->SetScriptType(componentClass.script);
			AddComponent(anchor);
			return anchor;
		}
		const TypeInfo* const componentType{ componentClass.native };
		if (componentType == nullptr || !componentType->CanConstruct())
		{
			return nullptr;
		}
		if (componentType->IsChildOf(ScriptComponent::StaticTypeInfo()))
		{
			// アンカーは「どのスクリプトか」が無いと意味を持たない(型が空のまま追加の通知が出る)。
			ZEN_LOG(LogEntity, Error, u8"スクリプトの部品は ComponentClass::Script(型名)で作ってください(ScriptComponent を直接作れません)。");
			return nullptr;
		}
		// ZNCLASS(DisallowMultiple) の型は 2 個目を作らない(データの規則なので作る入口の 1 か所で守る。エディタ同期・cooked・
		// スクリプトの AddComponent が全部ここを通る)。同じ実型なら既存の 1 個を返す(値はそこへ入る = 取りこぼさない)。
		// 実型が違えば作れない。どちらも黙って通さない。
		if (const TypeInfo* const root{ componentType->FindDisallowMultipleRoot() })
		{
			EntityComponent* conflict{ nullptr };
			ForEachComponent([&](EntityComponent& component)
				{
					if (conflict == nullptr && component.GetTypeInfo().IsChildOf(*root))
					{
						conflict = &component;
					}
				});
			if (conflict != nullptr)
			{
				ZEN_LOG(LogEntity, Warning,
					u8"{Type} は同じ Entity に 1 個しか付けられません(DisallowMultiple)。2 個目は既存の個体へまとめます。",
					componentType->GetName());
				return &conflict->GetTypeInfo() == componentType ? conflict : nullptr;
			}
		}
		// 型からデフォルト構築する(EntityComponent 派生・単一継承で先頭サブオブジェクト前提)。
		// alignment は既定 new 境界内を想定(過大アラインのコンポーネントは未対応)。
		void* memory{ ::operator new(componentType->GetSize()) };
		componentType->ConstructAt(memory);
		EntityComponent* component{ static_cast<EntityComponent*>(memory) };
		AddComponent(component);
		return component;
	}

	void Entity::AddComponent(EntityComponent* component)
	{
		if (component == nullptr)
		{
			return;
		}
		// 必須コンポーネントを**先に**追加する(通知順も 要求→依存 になり、観測者=binder が
		// 依存コンポーネントを同期する時点で sibling(Transform 等)が既に居る)。
		ResolveRequiredComponents(*this, component->GetTypeInfo());
		component->_id = ComponentHandle{ g_nextComponentHandle.fetch_add(1, std::memory_order_relaxed) };
		// 所属の焼き込み(MarkChanged 用)。Entity 本体は slot_map のページに固定され(erase まで動かない)、component は
		// unique_ptr の実体なので、どちらも World*/EntityHandle を値で持てば dangle しない。
		component->_world = _world;
		component->_owner = _id;
		_components.push_back(std::unique_ptr<EntityComponent>(component)); // フラット(階層なし)
		// World 所属エンティティなら型索引へ入れて観測者へ通知する(World 未所属=単体構築のテスト等は索引外・無通知)。
		if (_world != nullptr)
		{
			_world->NotifyComponentAdded(_id, *this, *component);
		}
		// 追加も「変更」として積む(フィールド適用は同フレーム内=flush(PreRender)までに済む前提。
		// binder は OnComponentAdded では同期しないので、ここが追加系の描画反映の単一経路になる)。
		component->MarkChanged();
	}

	EntityComponent* Entity::FindComponentByType(TSubclassOf<EntityComponent> componentClass)
	{
		const TypeInfo* type{ componentClass.Get() };
		if (type == nullptr)
		{
			return nullptr;
		}
		for (const std::unique_ptr<EntityComponent>& component : _components)
		{
			// 実型の完全一致(&TypeInfo は型ごとに一意)。派生を拾いたい場面は FindComponentByType<T>() を使う。
			if (&component->GetTypeInfo() == type)
			{
				return component.get();
			}
		}
		return nullptr;
	}

	void Entity::DestroyComponent(const ComponentHandle componentHandle)
	{
		if (_world == nullptr)
		{
			DestroyComponentImmediate(componentHandle); // World 未所属(単体構築)= 同期点を持たない
			return;
		}
		// 自分のコンポーネントでない要求はキューに積まない(同期点でも no-op だが、無駄を残さない)。
		for (size_t i{ 0 }; i < _components.size(); ++i)
		{
			if (_components[i]->GetComponentHandle() == componentHandle)
			{
				_world->RequestDestroyComponent(_id, componentHandle);
				return;
			}
		}
	}

	void Entity::DestroyComponentImmediate(const ComponentHandle componentHandle)
	{
		for (size_t i{ 0 }; i < _components.size(); ++i)
		{
			if (_components[i]->GetComponentHandle() == componentHandle)
			{
				// 破棄の直前に通知する(観測者はまだ component を読める。binding/スクリプトの後始末点)。
				if (_world != nullptr)
				{
					_world->NotifyComponentRemoving(_id, *this, *_components[i]);
				}
				_components.erase(_components.begin() + static_cast<std::ptrdiff_t>(i));
				// 破棄も「変更」として積む(binding の解放自体は OnComponentRemoving 観測者が行うが、
				// flush の SyncEntity diff が索引の残滓を掃除する。component はもう無いので World へ直接)。
				if (_world != nullptr)
				{
					_world->AddChangedEntity(_id, ChangePropagation::Subtree, ChangeKind::Structure);
				}
				return;
			}
		}
	}

	void EntityComponent::MarkChanged(const ChangeKind kind)
	{
		// World 未所属(単体構築のテスト等)は no-op。
		if (_world == nullptr)
		{
			return;
		}
		// 伝播範囲は component の型が決める(TransformComponent だけが Subtree)。
		// 購読中の sink の未消費表へは毎回(sink ごとに「無ければ挿入・あれば OR」= dedup は表の単位。
		// 消費した sink へは同じ tick でも再び入る。ComponentBinding.md R3)。
		// 自分の ComponentHandle も添える(記録は部品ごと。消費者が「どの部品が変わったか」を引ける)。
		_world->RecordChange(_owner, kind, GetChangePropagation() == ChangePropagation::Subtree, _id.serial);
		// 最終マーク時刻(「このフレームに書かれたか」の判定用 = SplineComponent::Curve の古さ判定など)。
		_changedTick = _world->CurrentChangeTick();
	}
}
