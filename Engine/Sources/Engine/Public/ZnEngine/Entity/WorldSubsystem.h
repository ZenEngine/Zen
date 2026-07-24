#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Subsystems/SubsystemCollection.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	class World;
	class WorldSubsystem;

	// コレクション/依存ビルダーの実装は共通テンプレ(SubsystemCollection.h)。ここは World 版の別名のみ。
	using WorldSubsystemDependencyBuilder = TSubsystemDependencyBuilder<WorldSubsystem>;
	using WorldSubsystemCollection = TSubsystemCollection<World, WorldSubsystem>;

	/**
	* per-world 常駐サービスの基底(RenderScene 添付 / Physics / Animation / ScriptWorldContext /
	* World time-tick など、1 つの World に属する状態)。派生は ZEN_REFLECT_BODY を持ち(型キー登録)、
	* World の <see cref="WorldSubsystemCollection"/> へ Register される。
	*
	* ライフサイクル(EngineSubsystem と同形 + play/stop):
	*  - Initialize: 依存宣言(DeclareDependencies)からトポロジ順に。Deinitialize は逆順(手書き detach を撤廃)。
	*  - BeginPlay/EndPlay: play 開始/停止(GameWorld の実行制御)。physics/script の tick 開始などをここへ。
	*    編集中(EditorWorld)は Initialize までで BeginPlay は走らない。
	*
	* process-global サービス(RenderSystem/ResourceManager/TaskSystem/InputSystem/ScriptHost)は EngineLoop が
	* 所有し、各 WorldSubsystem は ctor 注入(参照)で受け取る。WorldSubsystem は「per-world 状態」だけを持つ。
	*/
	ZNCLASS()
	class ZNENGINE_API WorldSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		explicit WorldSubsystem(World& world) noexcept;
		virtual ~WorldSubsystem();

		WorldSubsystem(const WorldSubsystem&) = delete;
		WorldSubsystem& operator=(const WorldSubsystem&) = delete;
		WorldSubsystem(WorldSubsystem&&) noexcept = delete;
		WorldSubsystem& operator=(WorldSubsystem&&) noexcept = delete;

		virtual void DeclareDependencies(WorldSubsystemDependencyBuilder& builder) const;
		virtual void Initialize(WorldSubsystemCollection& collection);
		virtual void Deinitialize();
		virtual void BeginPlay();
		virtual void EndPlay();

	protected:
		[[nodiscard]] World& GetWorld() noexcept { return _world; }
		[[nodiscard]] const World& GetWorld() const noexcept { return _world; }

	private:
		World& _world;
	};
}
