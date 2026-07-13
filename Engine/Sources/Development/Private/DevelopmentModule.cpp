// Development モジュールの translation unit。
// コマンドレットは reflection 経由でのみ発見されるため、各コマンドレット TU の静的登録子が
// リンカに落とされると黙って消える。ここで全コマンドレット TU を連鎖参照し、ビルドシステムの
// /INCLUDE:ZenModuleAnchor_Development がこの TU ごと確実に取り込む(詳細は ModuleBoilerplate.h)。
// 新しいコマンドレット .cpp を足したら、ZEN_STATIC_REGISTRATION_TU を置いてここに追記すること。
#include <ZnCore/Modules/ModuleBoilerplate.h>

ZEN_PULL_TU_DECLARE(DevelopmentSchemaDumpCommandlet)
ZEN_PULL_TU_DECLARE(DevelopmentUiLayoutCookCommandlet)
ZEN_MODULE_BOILERPLATE_BEGIN(Development)
	ZEN_PULL_TU(DevelopmentSchemaDumpCommandlet)
	ZEN_PULL_TU(DevelopmentUiLayoutCookCommandlet)
ZEN_MODULE_BOILERPLATE_END()
