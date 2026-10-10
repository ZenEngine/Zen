#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_PULL_TU_DECLARE(WorldPartitionSubsystem)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, WorldPartition)
	ZEN_PULL_TU(WorldPartitionSubsystem)
ZEN_IMPLEMENT_MODULE_END()
