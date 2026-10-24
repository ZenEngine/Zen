#include <ZnEditorRuntime/EditorEngine.h>

namespace zen
{
	EditorEngine::EditorEngine()
		: _subsystems{ *this, u8"editor subsystem" }
	{
	}

	EditorEngine::~EditorEngine() = default;
}
