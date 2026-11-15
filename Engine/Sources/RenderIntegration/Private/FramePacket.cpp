#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneApplier.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogFramePacket, Info, All);

	namespace
	{
		constexpr size_t kInitialBytes{ 64 * 1024 }; // 足りなければ monotonic_buffer_resource が上流から足す
	}

	FramePacketSet::FramePacketSet()
		: _memory{ kInitialBytes }
	{
	}

	FramePacketSet::~FramePacketSet()
	{
		DestroyAll();
	}

	void* FramePacketSet::Allocate(const size_t bytes, const size_t alignment)
	{
		ZEN_ASSERT_MSG(_writable, u8"FramePacketSet: 組み立て中でないのに確保した(XxxFramePacket を置けるのは BeginBuild 〜 Publish の間だけ)");
		_allocatedBytes += bytes;
		return _memory.allocate(bytes, alignment);
	}

	void FramePacketSet::TrackCreated(frame_packet_detail::Node& node)
	{
		node.alive = true;
		node.nextCreated = _created;
		_created = &node;
	}

	void FramePacketSet::RegisterNode(const uint64_t typeKey, const char8_t* const name, frame_packet_detail::Node& node)
	{
		ZEN_ASSERT_MSG(_writable, u8"FramePacketSet: 公開した後に XxxFramePacket を登録しようとした");
		TypeList* list{ nullptr };
		for (uint32_t i{ 0 }; i < _typeCount; ++i)
		{
			if (_types[i].typeKey == typeKey)
			{
				list = &_types[i];
				break;
			}
		}
		if (list == nullptr)
		{
			ZEN_CHECK_MSG(_typeCount < kMaxTypes, u8"FramePacketSet: 型の数が上限を超えました(kMaxTypes)");
			list = &_types[_typeCount++];
			*list = TypeList{ typeKey, nullptr, nullptr };
		}
		// 同じ型は範囲のキーごとに 1 つ(後から置いた物で黙って上書きしない)。
		for (const frame_packet_detail::Node* existing{ list->first }; existing != nullptr; existing = existing->nextOfType)
		{
			if (existing->scopeKey == node.scopeKey)
			{
				ZEN_LOG(LogFramePacket, Error, u8"[FramePacket] {Type} を同じキーで 2 回置いています", StringView{ name });
				ZEN_CHECK_MSG(false, u8"FramePacketSet: 同じ型を同じキーで 2 回置いています");
			}
		}
		node.nextOfType = nullptr;
		if (list->last != nullptr)
		{
			list->last->nextOfType = &node;
		}
		else
		{
			list->first = &node;
		}
		list->last = &node;
		++_packetCount;
	}

	void FramePacketSet::CancelNode(frame_packet_detail::Node& node)
	{
		// 登録していない物をその場で壊す(メモリは退役時にまとめて返る)。
		if (node.alive)
		{
			node.alive = false;
			node.destroy(&node);
		}
	}

	const frame_packet_detail::Node* FramePacketSet::FirstNode(const uint64_t typeKey) const noexcept
	{
		for (uint32_t i{ 0 }; i < _typeCount; ++i)
		{
			if (_types[i].typeKey == typeKey)
			{
				return _types[i].first;
			}
		}
		return nullptr;
	}

	const frame_packet_detail::Node* FramePacketSet::FindNode(const uint64_t typeKey, const uint64_t scopeKey) const noexcept
	{
		for (const frame_packet_detail::Node* node{ FirstNode(typeKey) }; node != nullptr; node = node->nextOfType)
		{
			if (node->scopeKey == scopeKey)
			{
				return node;
			}
		}
		return nullptr;
	}

	void FramePacketSet::DestroyAll() noexcept
	{
		for (frame_packet_detail::Node* node{ _created }; node != nullptr; node = node->nextCreated)
		{
			if (node->alive)
			{
				node->alive = false;
				node->destroy(node);
			}
		}
		_created = nullptr;
		_typeCount = 0;
		_packetCount = 0;
		_allocatedBytes = 0;
		_memory.release(); // 確保済みの最初のブロックは使い回される
	}

	FrameHandoff::FrameHandoff() = default;
	FrameHandoff::~FrameHandoff() = default;

	FramePacketSet& FrameHandoff::BeginBuild(const uint64_t simFrame, const double timeSeconds, const float deltaSeconds)
	{
		// モデル A: 前のフレームが退役するまで次を組み立てない(公開中のまま組み立てると、描画が読んでいる物を潰す)。
		ZEN_ASSERT_MSG(_phase == Phase::Idle, u8"FrameHandoff: 前のフレームが退役する前に BeginBuild した");
		_set.packetId = _nextPacketId++;
		_set.simFrame = simFrame;
		_set.timeSeconds = timeSeconds;
		_set.deltaSeconds = deltaSeconds;
		_set._writable = true;
		_phase = Phase::Building;
		return _set;
	}

	void FrameHandoff::Publish()
	{
		ZEN_ASSERT_MSG(_phase == Phase::Building, u8"FrameHandoff: BeginBuild していないフレームを Publish した");
		_set._writable = false;
		_phase = Phase::Published;
	}

	const FramePacketSet* FrameHandoff::Published() const noexcept
	{
		return _phase == Phase::Published ? &_set : nullptr;
	}

	void FrameHandoff::Retire()
	{
		ZEN_ASSERT_MSG(_phase == Phase::Published, u8"FrameHandoff: 公開していないフレームを Retire した");
		_lastCompletedPacketId = _set.packetId;
		_set.DestroyAll(); // 寿命の終わり = ここで XxxFramePacket のデストラクタが走る
		_phase = Phase::Idle;
	}

	RenderSceneUpdateResult ApplyFrameSceneUpdate(const RenderSystem& system, const SceneUpdateFramePacket& sceneUpdate)
	{
		if (sceneUpdate.scene == nullptr || !system.IsLiveScene(sceneUpdate.scene, sceneUpdate.update.sceneEpoch))
		{
			RenderSceneUpdateResult result{};
			result.sequence = sceneUpdate.update.sequence;
			result.rejected = true; // 公開後に scene が破棄された / 別の scene が同じアドレスに作られた
			return result;
		}
		return sceneUpdate.scene->Applier().Apply(sceneUpdate.update);
	}
}
