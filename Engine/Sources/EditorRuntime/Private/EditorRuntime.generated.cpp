// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorPickingSubsystem.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EditorLinkSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(EditorLinkSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EditorPickingSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(EditorPickingSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EditorSubsystem)
ZEN_END_REFLECT(EditorSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SceneSyncSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(SceneSyncSubsystem)
}
