#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen::scenesync
{
	// replica 上の 1 エンティティ(編集モデルの軽量コピー)。Editor の u64 EntityId で対応付ける。
	struct ReplicaEntity
	{
		uint64_t id{ 0 };
		std::string name;
		uint64_t parent{ 0 }; // 0 = ルート(EntityId::None)
		std::vector<uint64_t> children;
	};

	// シーン同期の「Runtime 側」replica(C# RuntimeSceneReplica と同等)。差分/スナップショットを適用して
	// Entity replica を保持する。ロード(Begin..End)中は確定前(描画/スクリプトは EndLoad まで抑制する想定)。
	// 本クラスはネイティブ ECS(EntityWorld)とは独立で、まずプロトコル往復を成立させる参照実装。
	class SceneSyncReplica final
	{
	public:
		void BeginLoad()
		{
			_loading = true;
			_entities.clear();
			_roots.clear();
		}

		void EndLoad() { _loading = false; }

		[[nodiscard]] bool IsLoading() const { return _loading; }
		[[nodiscard]] size_t Count() const { return _entities.size(); }

		[[nodiscard]] const ReplicaEntity* Find(uint64_t id) const
		{
			const auto it{ _entities.find(id) };
			return it == _entities.end() ? nullptr : &it->second;
		}

		void Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name)
		{
			ReplicaEntity entity{};
			entity.id = id;
			entity.name = std::move(name);
			entity.parent = parent;
			_entities[id] = std::move(entity);

			std::vector<uint64_t>& siblings{ Siblings(parent) };
			siblings.insert(siblings.begin() + static_cast<ptrdiff_t>(Clamp(index, siblings.size())), id);
		}

		void Destroy(uint64_t id)
		{
			const auto it{ _entities.find(id) };
			if (it == _entities.end())
			{
				return;
			}
			const std::vector<uint64_t> children{ it->second.children }; // コピーしてから再帰
			for (const uint64_t child : children)
			{
				Destroy(child);
			}
			std::vector<uint64_t>& siblings{ Siblings(it->second.parent) };
			siblings.erase(std::remove(siblings.begin(), siblings.end(), id), siblings.end());
			_entities.erase(id);
		}

		void Rename(uint64_t id, std::string name)
		{
			const auto it{ _entities.find(id) };
			if (it != _entities.end())
			{
				it->second.name = std::move(name);
			}
		}

		void Reparent(uint64_t id, uint64_t newParent, int32_t index)
		{
			const auto it{ _entities.find(id) };
			if (it == _entities.end())
			{
				return;
			}
			std::vector<uint64_t>& oldSiblings{ Siblings(it->second.parent) };
			oldSiblings.erase(std::remove(oldSiblings.begin(), oldSiblings.end(), id), oldSiblings.end());

			it->second.parent = newParent;
			std::vector<uint64_t>& siblings{ Siblings(newParent) };
			siblings.insert(siblings.begin() + static_cast<ptrdiff_t>(Clamp(index, siblings.size())), id);
		}

	private:
		std::vector<uint64_t>& Siblings(uint64_t parent)
		{
			if (parent != 0)
			{
				const auto it{ _entities.find(parent) };
				if (it != _entities.end())
				{
					return it->second.children;
				}
			}
			return _roots;
		}

		static size_t Clamp(int32_t index, size_t count)
		{
			if (index < 0)
			{
				return 0;
			}
			const size_t i{ static_cast<size_t>(index) };
			return i > count ? count : i;
		}

		std::unordered_map<uint64_t, ReplicaEntity> _entities;
		std::vector<uint64_t> _roots;
		bool _loading{ false };
	};
}
