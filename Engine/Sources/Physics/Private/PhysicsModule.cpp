#include <ZnCore/Memory/Memory.h>

// Physics モジュールの translation unit。DLL ビルド時の global operator new/delete を
// zen::Memory(単一共有ヒープ)へ集約する規約([[module-memory-overrides]])。
// Jolt 静的ライブラリ内部の new/delete もリンク時にこれへ解決される。
#if defined(ZEN_PHYSICS_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー + 自己登録 TU の連鎖(詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_PULL_TU_DECLARE(PhysicsPhysicsWorld)
ZEN_MODULE_BOILERPLATE_BEGIN(Physics)
	ZEN_PULL_TU(PhysicsPhysicsWorld)
ZEN_MODULE_BOILERPLATE_END()
