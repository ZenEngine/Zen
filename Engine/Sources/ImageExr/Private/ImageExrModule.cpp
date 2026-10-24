#include <ZnCore/Modules/ModuleManager.h>

// 静的リンクアンカー(自己登録 TU なし。境界関数 ExrDecode のみのライブラリ)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, ImageExr)
