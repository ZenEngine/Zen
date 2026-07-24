#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>

namespace zen
{
	// WorldSubsystem の型キー用(フィールド登録なし=識別のみ)。ZenHeaderTool 管轄外(ZNCLASS ではない)ため手書き。
	// 抽象クラスだが SetOps は default 構築不可型で no-op になるため登録できる。
	ZEN_BEGIN_REFLECT_CLASS(ScriptComponentSink)
	ZEN_END_REFLECT(ScriptComponentSink)
}

// この TU の静的登録子を消させないリンクアンカー(<Module>Module.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(EngineScriptComponentSink)
