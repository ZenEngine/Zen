#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
// Core の自己登録: ReflectionCoreType.cpp(数学型の TypeRegistrar 群)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_PULL_TU_DECLARE(CoreReflectionCoreType)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, Core)
	ZEN_PULL_TU(CoreReflectionCoreType)
ZEN_IMPLEMENT_MODULE_END()
