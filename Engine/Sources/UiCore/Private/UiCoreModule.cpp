#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
// UiCore.generated.cpp(リフレクション登録)は代表型 UiWidget の StaticTypeInfo 参照で引き込む。
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnUiCore/Widgets/UiWidget.h>
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, UiCore)
	ZEN_PULL_REFLECTED_TYPES(::zen::ui::UiWidget)
ZEN_IMPLEMENT_MODULE_END()
