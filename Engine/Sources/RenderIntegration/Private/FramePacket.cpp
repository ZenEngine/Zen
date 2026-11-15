#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneApplier.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnCore/AssertionMacros.h>
#include <utility>

namespace zen
{
	namespace
	{
		constexpr size_t kInitialPacketBytes{ 64 * 1024 }; // 足りなければ monotonic_buffer_resource が上流から足す
	}

	FrameHandoff::FrameHandoff()
		: _memory{ kInitialPacketBytes }
	{
	}

	FrameHandoff::~FrameHandoff() = default;

	FramePacket& FrameHandoff::BeginBuild(const uint64_t simFrame, const double timeSeconds, const float deltaSeconds)
	{
		// モデル A: 前のパケットが退役するまで次を組み立てない(公開中のまま組み立てると、描画が読んでいる配列を潰す)。
		ZEN_ASSERT_MSG(_phase == Phase::Idle, u8"FrameHandoff: 前のパケットが退役する前に BeginBuild した");
		_memory.release(); // 前のパケットの配列を捨てる(確保済みの最初のブロックは使い回される)
		_allocatedBytes = 0;
		_sceneUpdates.clear();
		_packet = FramePacket{};
		_packet.packetId = _nextPacketId++;
		_packet.simFrame = simFrame;
		_packet.timeSeconds = timeSeconds;
		_packet.deltaSeconds = deltaSeconds;
		_phase = Phase::Building;
		return _packet;
	}

	void* FrameHandoff::Allocate(const size_t bytes, const size_t alignment)
	{
		ZEN_ASSERT_MSG(_phase == Phase::Building, u8"FrameHandoff: 組み立て中でないパケットから確保した");
		_allocatedBytes += bytes;
		return _memory.allocate(bytes, alignment);
	}

	void FrameHandoff::AddSceneUpdate(RenderScene* const scene, RenderSceneUpdate&& update)
	{
		ZEN_ASSERT_MSG(_phase == Phase::Building, u8"FrameHandoff: 組み立て中でないパケットへ scene の更新を足した");
		_sceneUpdates.push_back(FrameSceneUpdate{ scene, std::move(update) });
	}

	void FrameHandoff::Publish()
	{
		ZEN_ASSERT_MSG(_phase == Phase::Building, u8"FrameHandoff: BeginBuild していないパケットを Publish した");
		_packet.sceneUpdates = Span<const FrameSceneUpdate>{ _sceneUpdates.data(), _sceneUpdates.size() };
		_phase = Phase::Published;
	}

	const FramePacket* FrameHandoff::Published() const noexcept
	{
		return _phase == Phase::Published ? &_packet : nullptr;
	}

	void FrameHandoff::Retire()
	{
		ZEN_ASSERT_MSG(_phase == Phase::Published, u8"FrameHandoff: 公開していないパケットを Retire した");
		_lastCompletedPacketId = _packet.packetId;
		_phase = Phase::Idle;
	}

	RenderSceneUpdateResult ApplyFrameSceneUpdate(const RenderSystem& system, const FrameSceneUpdate& sceneUpdate)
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
