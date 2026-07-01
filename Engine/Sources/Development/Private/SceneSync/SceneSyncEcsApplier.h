#pragma once

#include <ZnEngine/Entity/EntityWorld.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen::scenesync
{
	// シーン同期メッセージを実 ECS(EntityWorld)へ適用するアダプタ。editor の u64 EntityId と
	// native EntityId(slot_map ハンドル)を対応付け、Spawn/Destroy で実エンティティを生成/破棄、
	// name は Entity へ、親子は EntityWorld の階層へ反映する(Unity 流: エンティティ階層=transform 親子)。
	// ApplyMessage<TTarget> の TTarget として使える(BeginLoad/EndLoad/Spawn/Destroy/Rename/Reparent)。
	class SceneSyncEcsApplier final
	{
	public:
		explicit SceneSyncEcsApplier(EntityWorld& world) : _world{ world } {}

		void BeginLoad()
		{
			const std::vector<EntityId> roots{ _world.Roots() }; // 子孫ごと破棄(コピーしてから)
			for (const EntityId root : roots)
			{
				_world.DestroyEntity(root);
			}
			_toNative.clear();
			_toEditor.clear();
			_loading = true;
		}

		void EndLoad() { _loading = false; }

		void Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name)
		{
			const EntityId nativeId{ _world.CreateEntity(std::move(name)) };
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
		}

		void Destroy(uint64_t id)
		{
			const auto it{ _toNative.find(id) };
			if (it == _toNative.end())
			{
				return;
			}
			const EntityId nativeRoot{ it->second };
			EraseSubtreeFromMaps(nativeRoot); // editor↔native マップを子孫ごと掃除
			_world.DestroyEntity(nativeRoot); // native 側は子孫ごと破棄
		}

		void Rename(uint64_t id, std::string name)
		{
			const auto it{ _toNative.find(id) };
			if (it != _toNative.end())
			{
				if (Entity* entity{ _world.GetEntity(it->second) })
				{
					entity->SetName(std::move(name));
				}
			}
		}

		void Reparent(uint64_t id, uint64_t parent, int32_t index)
		{
			const auto it{ _toNative.find(id) };
			if (it == _toNative.end())
			{
				return;
			}
			EntityId nativeParent{};
			if (parent != 0)
			{
				const auto pit{ _toNative.find(parent) };
				if (pit != _toNative.end())
				{
					nativeParent = pit->second;
				}
			}
			_world.SetParent(it->second, nativeParent, index);
		}

		[[nodiscard]] bool IsLoading() const { return _loading; }
		[[nodiscard]] size_t Count() const { return _toNative.size(); }

		// editor id → native EntityId(未知は default の無効ハンドル)。
		[[nodiscard]] EntityId Native(uint64_t editorId) const
		{
			const auto it{ _toNative.find(editorId) };
			return it == _toNative.end() ? EntityId{} : it->second;
		}

	private:
		static uint64_t Raw(EntityId id) { return static_cast<uint64_t>(id); }

		// native 部分木を辿り、editor↔native マップから取り除く(native 破棄前に呼ぶ)。
		void EraseSubtreeFromMaps(EntityId native)
		{
			if (const Entity* entity{ _world.GetEntity(native) })
			{
				const std::vector<EntityId> children{ entity->GetChildren() };
				for (const EntityId child : children)
				{
					EraseSubtreeFromMaps(child);
				}
			}
			const auto rit{ _toEditor.find(Raw(native)) };
			if (rit != _toEditor.end())
			{
				_toNative.erase(rit->second);
				_toEditor.erase(rit);
			}
		}

		EntityWorld& _world;
		std::unordered_map<uint64_t, EntityId> _toNative; // editor u64 → native ハンドル
		std::unordered_map<uint64_t, uint64_t> _toEditor; // native raw → editor u64(破棄掃除用)
		bool _loading{ false };
	};
}
