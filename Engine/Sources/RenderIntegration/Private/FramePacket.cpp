#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderer/RenderScene.h>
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

	FrameSceneKey FrameSceneKey::Of(const RenderScene* const scene) noexcept
	{
		return FrameSceneKey{ scene != nullptr ? scene->Epoch() : 0 };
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
		node.registered = true;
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

	uint32_t FramePacketSet::UnappliedChangeCount() const noexcept
	{
		uint32_t count{ 0 };
		for (const frame_packet_detail::Node* node{ _created }; node != nullptr; node = node->nextCreated)
		{
			if (node->registered && node->kind == FramePacketKind::Change && !node->applied)
			{
				++count;
			}
		}
		return count;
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
		// 変更は「ちょうど 1 回適用する」契約。適用されないまま捨てると、ゲーム側は渡したつもり・描画側は受け取っていない、でずれる。
		if (_set.UnappliedChangeCount() != 0)
		{
			for (const frame_packet_detail::Node* node{ _set._created }; node != nullptr; node = node->nextCreated)
			{
				if (node->registered && node->kind == FramePacketKind::Change && !node->applied)
				{
					ZEN_LOG(LogFramePacket, Error, u8"[FramePacket] 変更 {Type} が適用されないまま退役しました(フレーム {Id})",
						StringView{ node->name }, _set.packetId);
				}
			}
			ZEN_ASSERT_MSG(false, u8"FrameHandoff: 適用されていない変更(FramePacketKind::Change)を残したまま Retire した");
		}
		_lastCompletedPacketId = _set.packetId;
		_set.DestroyAll(); // 寿命の終わり = ここで XxxFramePacket のデストラクタが走る
		_phase = Phase::Idle;
	}

	void FrameHandoff::Discard()
	{
		ZEN_ASSERT_MSG(_phase == Phase::Published, u8"FrameHandoff: 公開していないフレームを Discard した");
		// 描かずに捨てる: 完了の連番は進めない(このフレームは描画が使い終えていない)。
		_set.DestroyAll();
		_phase = Phase::Idle;
	}

	void PublishRenderCommands(RenderSystem& system, FramePacketSet& packets)
	{
		if (system.PendingCommands().IsEmpty())
		{
			return;
		}
		packets.Create<RenderCommandsFramePacket>()->commands = system.TakePendingCommands();
	}

	size_t ApplyRenderCommands(RenderSystem& system, const FramePacketSet& published)
	{
		const RenderCommandsFramePacket* const packet{ published.Find<RenderCommandsFramePacket>() };
		if (packet == nullptr)
		{
			return 0;
		}
		const size_t applied{ system.ApplyCommands(packet->commands) };
		published.MarkApplied(*packet);
		return applied;
	}

	void ApplyMeshRetire(RenderSystem& system, const MeshRetireFramePacket& retire)
	{
		RenderMeshSystem& meshes{ system.GetRenderMeshSystem() };
		for (const RenderAssetKey& key : retire.keys)
		{
			(void)meshes.Retire(key);
		}
		for (const RenderAssetKey& key : retire.skinnedKeys)
		{
			(void)meshes.RetireSkinned(key);
		}
	}

	void ApplyMeshPrepare(RenderSystem& system, const MeshPrepareFramePacket& prepare)
	{
		RenderMeshSystem& meshes{ system.GetRenderMeshSystem() };
		for (const RenderMeshSystem::PrepareRequest& request : prepare.requests)
		{
			meshes.EnqueuePreparation(request);
		}
		for (const RenderMeshSystem::SkinnedPrepareRequest& request : prepare.skinnedRequests)
		{
			meshes.EnqueueSkinnedPreparation(request);
		}
	}

	void CollectMeshPreparationResults(RenderSystem& system, FrameResults& results)
	{
		system.GetRenderMeshSystem().TakePreparationResults(results.preparedMeshes);
	}

	void CollectPickResults(RenderSystem& system, FrameResults& results)
	{
		std::vector<RenderSystem::PickResult> harvested{};
		system.TakeHarvestedPickResults(harvested);
		for (const RenderSystem::PickResult& result : harvested)
		{
			ViewportId viewport{};
			viewport.raw = result.viewportId;
			results.picks.push_back(FrameResults::Pick{ viewport, result.pickingId });
		}
	}

	uint32_t DeliverFrameResults(FrameResults& results, ViewportContextRegistry& viewports)
	{
		uint32_t delivered{ 0 };
		for (const FrameResults::Pick& pick : results.picks)
		{
			if (ViewportContext* const context{ viewports.get(pick.viewport) })
			{
				context->DeliverPickResult(pick.pickingId);
				++delivered;
			}
		}
		for (FrameResults::Capture& capture : results.captures)
		{
			if (ViewportContext* const context{ viewports.get(capture.viewport) })
			{
				context->DeliverCapture(std::move(capture.result));
				++delivered;
			}
		}
		results.Clear(); // preparedMeshes も空にする(呼び手が先に結線層へ配っている)
		return delivered;
	}
}
