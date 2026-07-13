#include <ZnCore/Memory/Memory.h>

// Engine モジュールの translation unit。
// 現状は Engine を DLL ビルドするときの global operator new/delete オーバーライドのみ
// (この DLL の確保をエンジンアロケータ zen::Memory=Core.dll 実体へ集約。詳細は Core/Private/CoreModule.cpp)。
// 将来 IMPLEMENT_MODULE 等モジュール単位のコードもここに置く。
#if defined(ZEN_ENGINE_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー + 自己登録 TU の連鎖(詳細は ModuleBoilerplate.h)。
// Engine の自己登録: Engine.generated.cpp(コンポーネントのリフレクション。代表型 TransformComponent の
// StaticTypeInfo 参照で引き込む)、Commandlet 基底、ScriptComponentSink。
#include <ZnCore/Modules/ModuleBoilerplate.h>
#include <ZnEngine/Entity/TransformComponent.h>
ZEN_PULL_TU_DECLARE(EngineCommandlet)
ZEN_PULL_TU_DECLARE(EngineScriptComponentSink)
ZEN_MODULE_BOILERPLATE_BEGIN(Engine)
	ZEN_PULL_REFLECTED_TYPES(::zen::TransformComponent)
	ZEN_PULL_TU(EngineCommandlet)
	ZEN_PULL_TU(EngineScriptComponentSink)
ZEN_MODULE_BOILERPLATE_END()
