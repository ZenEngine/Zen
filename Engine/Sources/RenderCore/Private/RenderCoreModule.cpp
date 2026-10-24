// RenderCore モジュールの translation unit。
// モジュール宣言(登録 + 静的リンクアンカー + DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, RenderCore)
