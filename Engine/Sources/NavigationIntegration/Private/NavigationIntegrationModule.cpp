#include <ZnCore/Memory/Memory.h>

// モジュール宣言 + 自己登録 TU の連鎖(登録/アンカー/DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
// NavigationIntegration.generated.cpp(コンポーネントのリフレクション)は代表型 NavMeshBoundsComponent の参照で引き込む。
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnNavigationIntegration/NavigationComponents.h>
ZEN_PULL_TU_DECLARE(NavigationIntegrationWorldNavigation)
ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, NavigationIntegration)
	ZEN_PULL_REFLECTED_TYPES(::zen::NavMeshBoundsComponent)
	ZEN_PULL_TU(NavigationIntegrationWorldNavigation)
ZEN_IMPLEMENT_MODULE_END()
