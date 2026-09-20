#include "SceneSyncWorldApplier.h"

#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityAssembly.h> // 組み立ての単一入口(cooked 実体化と共通)
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h> // ホットリロードのプレビュー通知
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

	SceneSyncWorldApplier::SceneSyncWorldApplier(World& world, ResourceManager& resources, RenderSceneBinder& renderBinding)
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
		_renderBinding.OnAssetPathRegistered(asset);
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
		_renderBinding.Reset();
		const std::vector<EntityHandle> roots{ _world.Roots() };
		for (const EntityHandle root : roots)
		{
			_world.DestroyEntityImmediate(root);
		}
		_toNative.clear();
		_toEditor.clear();
	}

	void SceneSyncWorldApplier::EndLoad()
	{
	}

	void SceneSyncWorldApplier::Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name, const bool visible)
	{
		const EntityHandle nativeId{ _world.CreateEntity(std::move(name)) };
		_toNative[id] = nativeId;
		_toEditor[Raw(nativeId)] = id;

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
	void SceneSyncWorldApplier::AttachComponent(uint64_t id, const std::string& typeName, Span<const std::byte> blob)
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
		if (resolved.native != nullptr)
		{
			if (EntityComponent* component{ UpsertNativeComponent(*entity, *resolved.native) })
			{
				(void)ApplyNamedFieldDocument(*component, *resolved.native, blob, _resources);
			}
		}
		else if (resolved.script)
		{
			(void)AttachScriptComponent(_world, it->second, *entity, typeNameView, blob);
		}
	}

	// エンティティからコンポーネントを取り除く(native / スクリプトとも EntityAssembly)。
	void SceneSyncWorldApplier::DetachComponent(uint64_t id, const std::string& typeName)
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
}
