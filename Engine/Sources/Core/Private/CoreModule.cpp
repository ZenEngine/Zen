#include <ZnCore/Memory/Memory.h>

// Core モジュールの translation unit。
// 現状は Core を DLL ビルドするときの global operator new/delete オーバーライドのみ
// (この DLL の確保をエンジンアロケータ zen::Memory=Core.dll 実体へ集約。詳細は Core/Private/CoreModule.cpp)。
// 将来 IMPLEMENT_MODULE 等モジュール単位のコードもここに置く。
#if defined(ZEN_CORE_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー + 自己登録 TU の連鎖(詳細は ModuleBoilerplate.h)。
// Core の自己登録: ReflectionCoreType.cpp(数学型の TypeRegistrar 群)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_PULL_TU_DECLARE(CoreReflectionCoreType)
ZEN_MODULE_BOILERPLATE_BEGIN(Core)
	ZEN_PULL_TU(CoreReflectionCoreType)
ZEN_MODULE_BOILERPLATE_END()
