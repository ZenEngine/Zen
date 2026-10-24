#include <ZnEngine/Entity/PlayWorldSetup.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <ZnMeshCook/SkinnedMesh.h>

#include <gtest/gtest.h>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// 実行用 World の起動順(PopulatePlayWorld)の回帰テスト。2026-09-14 の実害: EnterPlay が「複製 → サブシステム登録」の
// 順だったため、複製時の NotifyEntityReady を WorldAnimationAttachment/WorldPhysicsAttachment が取り逃し、
// Animation::Play が無効ハンドルを返して PIE のキャラクターが T ポーズのまま動いた。
// ここでは「有効ハンドルが返る」だけでなく「ポーズ時刻が進む」「停止して再 Play しても成立する」まで見る。
namespace
{
	using namespace zen;

	constexpr Guid kSkeletonGuid{ 0x5E1, 0x2 };
	constexpr Guid kMeshGuid{ 0x5E2, 0x2 };
	constexpr Guid kClipGuid{ 0xA71E, 0x2 };

	[[nodiscard]] SkeletonData MakeSkeleton()
	{
		SkeletonData skeleton{};
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		skeleton.joints.push_back(root);
		return skeleton;
	}

	/** duration=1s(frameRate=1, 2 フレーム)。 */
	[[nodiscard]] AnimClipData MakeClip()
	{
		AnimClipData clip{};
		clip.frameRate = 1.0f;
		clip.frameCount = 2;
		clip.duration = 1.0f;
		clip.jointPathHashes = { HashJointPath(u8"root") };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clip.translations.insert(clip.translations.end(), { 0.0f, 0.0f, 0.0f });
			clip.scales.push_back(1.0f);
		}
		return clip;
	}

	struct Fixture final
	{
		ResourceManager resources{};
		World editor{};
		TResourcePtr<ResAnimClip> clip{};
		TResourcePtr<ResSkinnedMesh> mesh{};
		EntityHandle editorPlayer{};

		Fixture()
		{
			ResSkeleton skeleton{ ResSkeleton::FromSkeletonData(MakeSkeleton()) };
			skeleton.SetSourceGuid(kSkeletonGuid);
			(void)resources.AddProcedural<ResSkeleton>(std::move(skeleton));
			ResAnimClip clipResource{ ResAnimClip::FromClipData(MakeClip()) };
			clipResource.SetSourceGuid(kClipGuid);
			clip = resources.AddProcedural<ResAnimClip>(std::move(clipResource));
			ResSkinnedMesh meshResource{ ResSkinnedMesh::FromSkeletonBinding(kSkeletonGuid) };
			meshResource.SetSourceGuid(kMeshGuid);
			mesh = resources.AddProcedural<ResSkinnedMesh>(std::move(meshResource));

			// 編集用 World: サブシステム無し(データだけの World)。Player=Transform+SkinnedMesh。
			editorPlayer = editor.CreateEntity("Player");
			Entity* const entity{ editor.GetEntity(editorPlayer) };
			entity->AddComponent(new TransformComponent{});
			auto* const meshComponent{ new SkinnedMeshComponent{} };
			meshComponent->SetMesh(mesh);
			entity->AddComponent(meshComponent);
		}

		void RegisterAndInitialize(World& game) const
		{
			game.Subsystems().Register<WorldAnimationAttachment>(nullptr, const_cast<ResourceManager&>(resources));
			ASSERT_TRUE(game.Subsystems().Initialize());
		}

		[[nodiscard]] static EntityHandle GameIdOf(const std::vector<EntityHandleRemap>& remap, const EntityHandle editorId)
		{
			for (const EntityHandleRemap& entry : remap)
			{
				if (entry.src == editorId) { return entry.dst; }
			}
			return EntityHandle::invalid();
		}
	};

	// 1 回分の play: 起動 → Play → ポーズ時刻が進む → 停止(EndPlay+Deinitialize)。
	void RunOnePlaySession(Fixture& fixture)
	{
		World game{};
		const std::vector<EntityHandleRemap> remap{ PopulatePlayWorld(game, fixture.editor,
			[&fixture](World& world) { fixture.RegisterAndInitialize(world); }) };
		game.Subsystems().BeginPlay();
		WorldAnimationAttachment& animation{ game.Subsystems().GetRequired<WorldAnimationAttachment>() };
		const EntityHandle player{ Fixture::GameIdOf(remap, fixture.editorPlayer) };
		ASSERT_FALSE(player == EntityHandle::invalid());
		// 複製された参照は id のみ(解決は描画 binder の仕事)。ヘッドレスでは binder が居ないので、ここで解決を模擬する。
		game.GetEntity(player)->FindComponentByType<SkinnedMeshComponent>()->SetMesh(fixture.mesh);

		AnimPlayRequest request{};
		request.clip = fixture.clip;
		request.loop = true;
		const AnimPlaybackHandle handle{ animation.Play(player, request) };
		ASSERT_TRUE(handle.IsValid()) << "複製されたエンティティが Animation に登録されていない(起動順の退行)";

		for (int frame = 0; frame < 3; ++frame)
		{
			animation.EvaluatePoses(0.2f);
		}
		const AnimPlaybackStatus status{ animation.GetStatus(handle) };
		EXPECT_TRUE(status.playing);
		EXPECT_GT(status.time, 0.3f) << "有効ハンドルでもポーズ時刻が進んでいない";

		game.Subsystems().EndPlay();
		game.Subsystems().Deinitialize();
	}
}

TEST(PlayWorldSetupTest, ClonedEntitiesAreRegisteredWithSubsystemsAndReplayWorks)
{
	Fixture fixture{};
	RunOnePlaySession(fixture); // play
	RunOnePlaySession(fixture); // stop → 再 play(新しい GameWorld)でも同じ結果
}

TEST(PlayWorldSetupTest, CloningBeforeSubsystemsMissesRegistration)
{
	// 逆順(複製 → 登録)が壊れることを固定しておく=この順序を別の呼び出し元で書き直したら気付ける。
	Fixture fixture{};
	World game{};
	const std::vector<EntityHandleRemap> remap{ CloneWorld(fixture.editor, game) };
	fixture.RegisterAndInitialize(game);
	game.Subsystems().BeginPlay();
	WorldAnimationAttachment& animation{ game.Subsystems().GetRequired<WorldAnimationAttachment>() };
	AnimPlayRequest request{};
	request.clip = fixture.clip;
	const AnimPlaybackHandle handle{ animation.Play(Fixture::GameIdOf(remap, fixture.editorPlayer), request) };
	EXPECT_FALSE(handle.IsValid());
	game.Subsystems().EndPlay();
	game.Subsystems().Deinitialize();
}
