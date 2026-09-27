#include "SceneSyncWorldApplier.h"

#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityAssembly.h> // 組み立ての単一入口(cooked 実体化と共通)
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h> // ホットリロードのプレビュー通知
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>

#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneSyncApplier, Info, All);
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
		if (ScriptComponentSink* sink{ _world.Subsystems().Get<ScriptComponentSink>() })
		{
			sink->BeginAttachBatch();
			_inLoadBatch = true;
		}
	}

	void SceneSyncWorldApplier::EndLoad()
	{
		if (_inLoadBatch)
		{
			_inLoadBatch = false;
			if (ScriptComponentSink* sink{ _world.Subsystems().Get<ScriptComponentSink>() })
			{
				sink->EndAttachBatch();
			}
		}
	}

	void SceneSyncWorldApplier::Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name, const bool visible)
	{
		const EntityHandle nativeId{ _world.CreateEntity(std::move(name)) };
		_toNative[id] = nativeId;
		_toEditor[Raw(nativeId)] = id;
		_world.SetStableKey(nativeId, Entity::StableKeyKind::Level, id); // 安定キー = エディタのセッション id(scene.dump の Id と同じ)

		if (parent != 0)
		{
			const auto it{ _toNative.find(parent) };
			if (it != _toNative.end())
			{
				_world.SetParent(nativeId, it->second, index);
			}
		}
		_world.SetVisible(nativeId, visible); // 初期状態(既定 true なら no-op)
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

	// エディタの ComponentInstance を具現化する: 型名の振り分け(native / スクリプト / 未知)と upsert は
	// EntityAssembly(cooked 実体化と同じ入口)。値の運び方だけがこの経路の差分(ZTFS v2 名前キー doc)。
	// 未知の型/壊れた payload は無視(スキーマずれに寛容=エディタが新しくても落ちない)。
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
		const StringView typeNameView{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() };
		const ComponentTypeResolution resolved{ ResolveComponentType(_world, typeNameView) };

		// 個体の特定: エディタのコンポーネント id → 対応表のハンドル。「この Entity に付いたまま」のときだけ同じ個体として扱う
		// (型の一致は下で確かめる。型が変わっていたら別の個体 = 新しく足す)。
		EntityComponent* known{ nullptr };
		if (componentId != 0)
		{
			if (const auto found{ _componentToNative.find(componentId) }; found != _componentToNative.end())
			{
				EntityComponent* candidate{ found->second.Resolve(_world) };
				if (candidate != nullptr && candidate->GetComponentHandle().owner == it->second)
				{
					known = candidate;
				}
			}
		}

		if (resolved.native != nullptr)
		{
			EntityComponent* component{ known != nullptr && &known->GetTypeInfo() == resolved.native ? known : nullptr };
			if (component == nullptr)
			{
				// 初めて見る id = 新しい個体(同じ型が既に付いていても足す)。id を持たない旧送信側だけが型で upsert する。
				component = componentId != 0
					? CreateNativeComponent(*entity, *resolved.native)
					: UpsertNativeComponent(*entity, *resolved.native);
			}
			if (component != nullptr)
			{
				if (componentId != 0)
				{
					_componentToNative[componentId] = component->GetComponentHandle();
				}
				EditorIdRefs refs{ *this };
				(void)ApplyNamedFieldDocument(*component, *resolved.native, blob, _resources, &refs);
			}
		}
		else if (resolved.script)
		{
			// スクリプトの値は managed が復号する(C++ は型を知らない)。中のオブジェクト参照(エディタのセッション id)だけ
			// 実行時ハンドルへ書き換えてから渡す。相手が未着なら 0 のまま = エディタが後で参照元を送り直す。
			std::vector<std::byte> fields{ blob.begin(), blob.end() };
			const EditorIdRefs refs{ *this };
			// ZTFS として読めない blob は何も書き換えずそのまま渡す(blob は C++ から見て不透明。復号は managed)。
			(void)TranslateObjectRefsInDocument(Span<std::byte>{ fields.data(), fields.size() }, refs);
			// 個体 = アンカー(ScriptComponent)。既知の id はそのアンカーへ値を送り直し、初めて見る id は新しいアンカーを足す。
			const ScriptComponent* anchor{ AttachScriptComponent(_world, it->second, *entity, typeNameView,
				Span<const std::byte>{ fields.data(), fields.size() },
				known != nullptr ? known->GetComponentHandle() : ComponentHandle{}, /*createNew*/ componentId != 0) };
			if (anchor != nullptr && componentId != 0)
			{
				_componentToNative[componentId] = anchor->GetComponentHandle();
			}
		}
	}

	// エンティティからコンポーネントを取り除く(native / スクリプトとも EntityAssembly)。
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
			// 個体を外す(native もスクリプトのアンカーも同じ: 破棄 → WorldObserver が binding / managed を外す)。
			// 対応表に居ない id = もう居ない(または届いていない)個体。型で代わりを探して別の個体を消さない。
			if (const auto found{ _componentToNative.find(componentId) }; found != _componentToNative.end())
			{
				(void)zen::DetachComponent(*entity, found->second);
				_componentToNative.erase(found);
			}
			return;
		}
		const StringView typeNameView{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() };
		const ComponentTypeResolution resolved{ ResolveComponentType(_world, typeNameView) };
		if (resolved.native != nullptr)
		{
			(void)DetachNativeComponent(*entity, *resolved.native);
		}
		else if (resolved.script)
		{
			(void)DetachScriptComponent(_world, it->second, *entity, typeNameView);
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

	ComponentHandle SceneSyncWorldApplier::EditorIdRefs::FindComponent(const uint64_t componentId) const
	{
		const auto it{ _owner._componentToNative.find(componentId) };
		return it != _owner._componentToNative.end() ? it->second : ComponentHandle{};
	}

	void SceneSyncWorldApplier::EditorIdRefs::LoadEntityRef(void* handle, const uint64_t entityId)
	{
		*static_cast<EntityHandle*>(handle) = FindEntity(entityId);
	}

	void SceneSyncWorldApplier::EditorIdRefs::LoadComponentRef(void* handle, uint64_t /*entityId*/, const uint64_t componentId)
	{
		// 型つき(TComponentHandle<T>)も同じレイアウト。代入するのは基底の 2 メンバだけ。
		ComponentHandle& target{ *static_cast<ComponentHandle*>(handle) };
		const auto it{ _owner._componentToNative.find(componentId) };
		target = it != _owner._componentToNative.end() ? it->second : ComponentHandle{};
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
