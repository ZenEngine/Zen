#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnEditorRuntime/EditorEngine.h>
#include <ZnEditorRuntime/EditorSubsystem.h>

#include <gtest/gtest.h>

#include <vector>

namespace
{
	struct EditorSubsystemEvents
	{
		std::vector<int> initialized;
		std::vector<int> deinitialized;
	};

	EditorSubsystemEvents* g_editorEvents{};

	class EditorFirstSubsystem final : public zen::EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EditorSubsystem::EditorSubsystem;

		void Initialize(zen::EditorSubsystemCollection&) override
		{
			g_editorEvents->initialized.push_back(1);
		}

		void Deinitialize() override
		{
			g_editorEvents->deinitialized.push_back(1);
		}
	};

	class EditorSecondSubsystem final : public zen::EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EditorSubsystem::EditorSubsystem;

		void DeclareDependencies(zen::EditorSubsystemDependencyBuilder& builder) const override
		{
			builder.Required<EditorFirstSubsystem>();
		}

		void Initialize(zen::EditorSubsystemCollection& collection) override
		{
			(void)collection.GetRequired<EditorFirstSubsystem>();
			g_editorEvents->initialized.push_back(2);
		}

		void Deinitialize() override
		{
			g_editorEvents->deinitialized.push_back(2);
		}
	};

	class EditorOptionalSubsystem final : public zen::EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EditorSubsystem::EditorSubsystem;

		void DeclareDependencies(zen::EditorSubsystemDependencyBuilder& builder) const override
		{
			builder.Optional<EditorFirstSubsystem>();
		}

		void Initialize(zen::EditorSubsystemCollection& collection) override
		{
			_observedOptional = collection.Get<EditorFirstSubsystem>() != nullptr;
			g_editorEvents->initialized.push_back(3);
		}

		[[nodiscard]] bool ObservedOptional() const noexcept { return _observedOptional; }

	private:
		bool _observedOptional{ false };
	};

	class EditorMissingDependencySubsystem final : public zen::EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		using EditorSubsystem::EditorSubsystem;

		void DeclareDependencies(zen::EditorSubsystemDependencyBuilder& builder) const override
		{
			builder.Required<EditorFirstSubsystem>();
		}
	};

	ZEN_BEGIN_REFLECT_CLASS(EditorFirstSubsystem)
		ZEN_REFLECT_SUPER(zen::EditorSubsystem)
	ZEN_END_REFLECT(EditorFirstSubsystem)

	ZEN_BEGIN_REFLECT_CLASS(EditorSecondSubsystem)
		ZEN_REFLECT_SUPER(zen::EditorSubsystem)
	ZEN_END_REFLECT(EditorSecondSubsystem)

	ZEN_BEGIN_REFLECT_CLASS(EditorOptionalSubsystem)
		ZEN_REFLECT_SUPER(zen::EditorSubsystem)
	ZEN_END_REFLECT(EditorOptionalSubsystem)

	ZEN_BEGIN_REFLECT_CLASS(EditorMissingDependencySubsystem)
		ZEN_REFLECT_SUPER(zen::EditorSubsystem)
	ZEN_END_REFLECT(EditorMissingDependencySubsystem)

	TEST(EditorSubsystemTest, RequiredDependencyControlsInitializeAndDeinitializeOrder)
	{
		EditorSubsystemEvents events{};
		g_editorEvents = &events;

		zen::EditorEngine editor{};
		editor.RegisterSubsystem<EditorSecondSubsystem>();
		editor.RegisterSubsystem<EditorFirstSubsystem>();

		ASSERT_TRUE(editor.InitializeSubsystems()) << zen::AsChar(editor.Subsystems().LastError().c_str());
		EXPECT_EQ(events.initialized, (std::vector<int>{ 1, 2 }));

		editor.DeinitializeSubsystems();
		EXPECT_EQ(events.deinitialized, (std::vector<int>{ 2, 1 }));

		g_editorEvents = nullptr;
	}

	TEST(EditorSubsystemTest, OptionalDependencyUsesGetWhenPresent)
	{
		EditorSubsystemEvents events{};
		g_editorEvents = &events;

		zen::EditorEngine editor{};
		editor.RegisterSubsystem<EditorOptionalSubsystem>();
		editor.RegisterSubsystem<EditorFirstSubsystem>();

		ASSERT_TRUE(editor.InitializeSubsystems()) << zen::AsChar(editor.Subsystems().LastError().c_str());
		const EditorOptionalSubsystem& subsystem{ editor.GetRequiredSubsystem<EditorOptionalSubsystem>() };
		EXPECT_TRUE(subsystem.ObservedOptional());
		EXPECT_EQ(events.initialized, (std::vector<int>{ 1, 3 }));

		editor.DeinitializeSubsystems();
		g_editorEvents = nullptr;
	}

	TEST(EditorSubsystemTest, MissingRequiredDependencyFailsBeforeInitialize)
	{
		EditorSubsystemEvents events{};
		g_editorEvents = &events;

		zen::EditorEngine editor{};
		editor.RegisterSubsystem<EditorMissingDependencySubsystem>();

		EXPECT_FALSE(editor.InitializeSubsystems());
		EXPECT_TRUE(events.initialized.empty());
		EXPECT_TRUE(editor.Subsystems().LastError().Contains(u8"Missing required editor subsystem dependency"));

		g_editorEvents = nullptr;
	}
}
