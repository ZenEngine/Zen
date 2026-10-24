#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
// Engine の自己登録: Engine.generated.cpp(コンポーネントのリフレクション。代表型 TransformComponent の
// StaticTypeInfo 参照で引き込む)、Commandlet 基底、ScriptComponentSink。
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Entity/TransformComponent.h>
ZEN_PULL_TU_DECLARE(EngineCommandlet)
ZEN_PULL_TU_DECLARE(EngineScriptComponentSink)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, Engine)
	ZEN_PULL_REFLECTED_TYPES(::zen::TransformComponent)
	ZEN_PULL_TU(EngineCommandlet)
	ZEN_PULL_TU(EngineScriptComponentSink)
ZEN_IMPLEMENT_MODULE_END()
