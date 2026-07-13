#include <ZnCore/Memory/Memory.h>

// EditorRuntime モジュールの translation unit。DLL ビルド時の global operator new/delete を
// zen::Memory(単一共有ヒープ)へ集約する規約([[module-memory-overrides]])。
#if defined(ZEN_EDITORRUNTIME_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー + 自己登録 TU の連鎖(詳細は ModuleBoilerplate.h)。
// EditorRuntime.generated.cpp(リフレクション登録)は代表型 EditorSubsystem の StaticTypeInfo 参照で引き込む。
#include <ZnCore/Modules/ModuleBoilerplate.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
ZEN_MODULE_BOILERPLATE_BEGIN(EditorRuntime)
	ZEN_PULL_REFLECTED_TYPES(::zen::EditorSubsystem)
ZEN_MODULE_BOILERPLATE_END()
