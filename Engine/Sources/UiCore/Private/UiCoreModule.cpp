#include <ZnCore/Memory/Memory.h>

// UiCore モジュールの translation unit。
// UiCore を DLL ビルドするときの global operator new/delete オーバーライド
// (この DLL の確保をエンジンアロケータ zen::Memory へ集約)。
#if defined(ZEN_UICORE_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー + 自己登録 TU の連鎖(詳細は ModuleBoilerplate.h)。
// UiCore.generated.cpp(リフレクション登録)は代表型 UiWidget の StaticTypeInfo 参照で引き込む。
#include <ZnCore/Modules/ModuleBoilerplate.h>
#include <ZnUiCore/Widgets/UiWidget.h>
ZEN_MODULE_BOILERPLATE_BEGIN(UiCore)
	ZEN_PULL_REFLECTED_TYPES(::zen::ui::UiWidget)
ZEN_MODULE_BOILERPLATE_END()
