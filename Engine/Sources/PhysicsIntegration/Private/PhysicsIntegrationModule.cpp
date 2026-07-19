#include <ZnCore/Memory/Memory.h>

// PhysicsIntegration モジュールの translation unit。DLL ビルド時の global operator new/delete を
// zen::Memory(単一共有ヒープ)へ集約する規約([[module-memory-overrides]])。
#if defined(ZEN_PHYSICSINTEGRATION_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー + 自己登録 TU の連鎖(詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_PULL_TU_DECLARE(PhysicsIntegrationWorldPhysicsAttachment)
ZEN_MODULE_BOILERPLATE_BEGIN(PhysicsIntegration)
	ZEN_PULL_TU(PhysicsIntegrationWorldPhysicsAttachment)
ZEN_MODULE_BOILERPLATE_END()
