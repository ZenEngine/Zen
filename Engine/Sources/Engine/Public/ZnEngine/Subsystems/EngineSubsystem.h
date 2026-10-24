#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Subsystems/SubsystemCollection.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	class Engine;
	class EngineSubsystem;

	// コレクション/依存ビルダーの実装は共通テンプレ(SubsystemCollection.h)。ここは Engine 版の別名のみ。
	using EngineSubsystemDependencyBuilder = TSubsystemDependencyBuilder<EngineSubsystem>;
	using EngineSubsystemCollection = TSubsystemCollection<Engine, EngineSubsystem>;

	/**
	* エンジン常駐サービスの基底。派生は ZEN_REFLECT_BODY を持ち(型キー登録に使う)、
	* Engine::RegisterSubsystem<T>() で登録される。初期化順は DeclareDependencies の宣言から
	* コレクションが解決する(Initialize 時に依存先が初期化済みであることを保証)。
	*/
	ZNCLASS()
	class ZNENGINE_API EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		explicit EngineSubsystem(Engine& engine) noexcept;
		virtual ~EngineSubsystem();

		EngineSubsystem(const EngineSubsystem&) = delete;
		EngineSubsystem& operator=(const EngineSubsystem&) = delete;
		EngineSubsystem(EngineSubsystem&&) noexcept = delete;
		EngineSubsystem& operator=(EngineSubsystem&&) noexcept = delete;

		virtual void DeclareDependencies(EngineSubsystemDependencyBuilder& builder) const;
		virtual void Initialize(EngineSubsystemCollection& collection);
		virtual void Deinitialize();

	protected:
		[[nodiscard]] Engine& GetEngine() noexcept { return _engine; }
		[[nodiscard]] const Engine& GetEngine() const noexcept { return _engine; }

	private:
		Engine& _engine;
	};
}
