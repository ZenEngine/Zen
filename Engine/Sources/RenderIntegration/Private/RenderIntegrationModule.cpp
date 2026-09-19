#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_PULL_TU_DECLARE(RenderIntegrationWorldRenderAttachment)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, RenderIntegration)
	ZEN_PULL_TU(RenderIntegrationWorldRenderAttachment)
ZEN_IMPLEMENT_MODULE_END()
