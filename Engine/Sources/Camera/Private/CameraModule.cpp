#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_PULL_TU_DECLARE(CameraWorldSpringArmAttachment)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, Camera)
	ZEN_PULL_TU(CameraWorldSpringArmAttachment)
ZEN_IMPLEMENT_MODULE_END()
