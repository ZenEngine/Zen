#include <ZnEditorRuntime/EditorSubsystem.h>

namespace zen
{
	EditorSubsystem::EditorSubsystem(EditorEngine& editor) noexcept
		: _editor{ editor }
	{
	}

	EditorSubsystem::~EditorSubsystem() = default;

	void EditorSubsystem::DeclareDependencies([[maybe_unused]] EditorSubsystemDependencyBuilder& builder) const
	{
	}

	void EditorSubsystem::Initialize([[maybe_unused]] EditorSubsystemCollection& collection)
	{
	}

	void EditorSubsystem::Deinitialize()
	{
	}
}
