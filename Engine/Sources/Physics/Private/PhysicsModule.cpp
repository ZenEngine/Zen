#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_PULL_TU_DECLARE(PhysicsPhysicsWorld)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, Physics)
	ZEN_PULL_TU(PhysicsPhysicsWorld)
ZEN_IMPLEMENT_MODULE_END()
