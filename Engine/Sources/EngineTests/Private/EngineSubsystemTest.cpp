#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Engine.h>
#include <ZnEngine/Subsystems/EngineSubsystem.h>

#include <gtest/gtest.h>

#include <vector>

namespace
{
	struct SubsystemEvents
	{
		std::vector<int> initialized;
		std::vector<int> deinitialized;
	};

	SubsystemEvents* g_events{};

	class FirstSubsystem final : public zen::EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EngineSubsystem::EngineSubsystem;

		void Initialize(zen::EngineSubsystemCollection&) override
		{
			g_events->initialized.push_back(1);
		}

		void Deinitialize() override
		{
			g_events->deinitialized.push_back(1);
		}
	};

	class SecondSubsystem final : public zen::EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EngineSubsystem::EngineSubsystem;

		void DeclareDependencies(zen::EngineSubsystemDependencyBuilder& builder) const override
		{
			builder.Required<FirstSubsystem>();
		}

		void Initialize(zen::EngineSubsystemCollection& collection) override
		{
			(void)collection.GetRequired<FirstSubsystem>();
			g_events->initialized.push_back(2);
		}

		void Deinitialize() override
		{
			g_events->deinitialized.push_back(2);
		}
	};

	class OptionalDependencySubsystem final : public zen::EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EngineSubsystem::EngineSubsystem;

		void DeclareDependencies(zen::EngineSubsystemDependencyBuilder& builder) const override
		{
			builder.Optional<FirstSubsystem>();
		}

		void Initialize(zen::EngineSubsystemCollection& collection) override
		{
			_observedOptional = collection.Get<FirstSubsystem>() != nullptr;
			g_events->initialized.push_back(3);
		}

		[[nodiscard]] bool ObservedOptional() const noexcept { return _observedOptional; }

	private:
		bool _observedOptional{ false };
	};

	class MissingDependencySubsystem final : public zen::EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EngineSubsystem::EngineSubsystem;

		void DeclareDependencies(zen::EngineSubsystemDependencyBuilder& builder) const override
		{
			builder.Required<FirstSubsystem>();
		}
	};

	class CycleASubsystem final : public zen::EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EngineSubsystem::EngineSubsystem;

		void DeclareDependencies(zen::EngineSubsystemDependencyBuilder& builder) const override;
	};

	class CycleBSubsystem final : public zen::EngineSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EngineSubsystem::EngineSubsystem;

		void DeclareDependencies(zen::EngineSubsystemDependencyBuilder& builder) const override
		{
			builder.Required<CycleASubsystem>();
		}
	};

	void CycleASubsystem::DeclareDependencies(zen::EngineSubsystemDependencyBuilder& builder) const
	{
		builder.Required<CycleBSubsystem>();
	}

	ZEN_BEGIN_REFLECT_CLASS(FirstSubsystem)
		ZEN_REFLECT_SUPER(zen::EngineSubsystem)
	ZEN_END_REFLECT(FirstSubsystem)

	ZEN_BEGIN_REFLECT_CLASS(SecondSubsystem)
		ZEN_REFLECT_SUPER(zen::EngineSubsystem)
	ZEN_END_REFLECT(SecondSubsystem)

	ZEN_BEGIN_REFLECT_CLASS(OptionalDependencySubsystem)
		ZEN_REFLECT_SUPER(zen::EngineSubsystem)
	ZEN_END_REFLECT(OptionalDependencySubsystem)

	ZEN_BEGIN_REFLECT_CLASS(MissingDependencySubsystem)
		ZEN_REFLECT_SUPER(zen::EngineSubsystem)
	ZEN_END_REFLECT(MissingDependencySubsystem)

	ZEN_BEGIN_REFLECT_CLASS(CycleASubsystem)
		ZEN_REFLECT_SUPER(zen::EngineSubsystem)
	ZEN_END_REFLECT(CycleASubsystem)

	ZEN_BEGIN_REFLECT_CLASS(CycleBSubsystem)
		ZEN_REFLECT_SUPER(zen::EngineSubsystem)
	ZEN_END_REFLECT(CycleBSubsystem)

	TEST(EngineSubsystemTest, RequiredDependencyControlsInitializeAndDeinitializeOrder)
	{
		SubsystemEvents events{};
		g_events = &events;

		zen::Engine engine{};
		engine.RegisterSubsystem<SecondSubsystem>();
		engine.RegisterSubsystem<FirstSubsystem>();

		ASSERT_TRUE(engine.InitializeSubsystems()) << zen::AsChar(engine.Subsystems().LastError().c_str());
		EXPECT_EQ(events.initialized, (std::vector<int>{ 1, 2 }));

		engine.DeinitializeSubsystems();
		EXPECT_EQ(events.deinitialized, (std::vector<int>{ 2, 1 }));

		g_events = nullptr;
	}

	TEST(EngineSubsystemTest, OptionalDependencyIsIgnoredWhenMissing)
	{
		SubsystemEvents events{};
		g_events = &events;

		zen::Engine engine{};
		engine.RegisterSubsystem<OptionalDependencySubsystem>();

		ASSERT_TRUE(engine.InitializeSubsystems()) << zen::AsChar(engine.Subsystems().LastError().c_str());
		const OptionalDependencySubsystem& subsystem{ engine.GetRequiredSubsystem<OptionalDependencySubsystem>() };
		EXPECT_FALSE(subsystem.ObservedOptional());
		EXPECT_EQ(events.initialized, (std::vector<int>{ 3 }));

		engine.DeinitializeSubsystems();
		g_events = nullptr;
	}

	TEST(EngineSubsystemTest, OptionalDependencyControlsOrderWhenPresent)
	{
		SubsystemEvents events{};
		g_events = &events;

		zen::Engine engine{};
		engine.RegisterSubsystem<OptionalDependencySubsystem>();
		engine.RegisterSubsystem<FirstSubsystem>();

		ASSERT_TRUE(engine.InitializeSubsystems()) << zen::AsChar(engine.Subsystems().LastError().c_str());
		const OptionalDependencySubsystem& subsystem{ engine.GetRequiredSubsystem<OptionalDependencySubsystem>() };
		EXPECT_TRUE(subsystem.ObservedOptional());
		EXPECT_EQ(events.initialized, (std::vector<int>{ 1, 3 }));

		engine.DeinitializeSubsystems();
		g_events = nullptr;
	}

	TEST(EngineSubsystemTest, MissingRequiredDependencyFailsBeforeInitialize)
	{
		SubsystemEvents events{};
		g_events = &events;

		zen::Engine engine{};
		engine.RegisterSubsystem<MissingDependencySubsystem>();

		EXPECT_FALSE(engine.InitializeSubsystems());
		EXPECT_TRUE(events.initialized.empty());
		EXPECT_TRUE(engine.Subsystems().LastError().Contains(u8"Missing required engine subsystem dependency"));

		g_events = nullptr;
	}

	TEST(EngineSubsystemTest, DependencyCycleFailsBeforeInitialize)
	{
		SubsystemEvents events{};
		g_events = &events;

		zen::Engine engine{};
		engine.RegisterSubsystem<CycleASubsystem>();
		engine.RegisterSubsystem<CycleBSubsystem>();

		EXPECT_FALSE(engine.InitializeSubsystems());
		EXPECT_TRUE(events.initialized.empty());
		EXPECT_TRUE(engine.Subsystems().LastError().Contains(u8"cycle"));

		g_events = nullptr;
	}
}
