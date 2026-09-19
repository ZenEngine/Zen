#pragma once

//----------------------------------------------------------------------
// 静的リンクアンカー(UE の PER_MODULE_BOILERPLATE / UELinkerFixups 相当)。
//
// 静的ライブラリのオブジェクトは「どこかから参照されない限り」リンクされず、TU 内の静的自己登録
// (ZEN_END_REFLECT の TypeRegistrar / ZEN_IMPLEMENT_MODULE の registrar 等)は黙って消える。
// これを whole-archive でなく、UE と同じ「明示アンカーの参照」で防ぐ:
//
//  - 各モジュールは <Module>Module.cpp に ZEN_IMPLEMENT_MODULE(<IModule 実装>, <プロジェクト名>) を、
//    EXE は Main.cpp に ZEN_IMPLEMENT_APPLICATION(<プロジェクト名>) を 1 つ置く(ModuleManager.h)。
//    アンカーはその中に含まれる。ここのマクロを直接書くのは ZEN_IMPLEMENT_MODULE_BEGIN/END の連鎖用だけ。
//  - Sharpmake(Zen.CommonProject.PostLink)が、そのモジュールを static lib としてリンクする
//    バイナリ(EXE/DLL)ごと、およびバイナリ自身に /INCLUDE:ZenModuleAnchor_<プロジェクト名> を発行し、
//    アンカーの TU をリンカに必ず取り込ませる(UE が UELinkerFixups.cpp 生成で行うことのリンカフラグ版)。
//  - 自己登録がアンカー TU 以外にもあるモジュールは、その TU 末尾に ZEN_STATIC_REGISTRATION_TU
//    を置き、ZEN_MODULE_BOILERPLATE_BEGIN/ZEN_PULL_TU/END で連鎖参照する
//    (UE の gen.cpp ごとの EmptyLinkFunctionForGeneratedCode 相当。
//     <Module>.generated.cpp へは ZenHeaderTool が自動で埋め込む)。
//
// アンカー漏れは /INCLUDE の未解決(LNK2001: ZenModuleAnchor_<Name>)として即座に露見する。
// 逆に「自己登録 TU を足したのに ZEN_PULL_TU し忘れた」はリンクエラーにならず登録だけ消えるので、
// 新しい自己登録 TU を作るときは必ずここの連鎖に足すこと。
//----------------------------------------------------------------------

/** モジュールアンカー(自己登録 TU がこの TU だけ/無いモジュール用)。モジュールにつき1回。 */
#define ZEN_MODULE_BOILERPLATE(ModuleName) \
	extern "C" void ZenModuleAnchor_##ModuleName(void); \
	extern "C" void ZenModuleAnchor_##ModuleName(void) {}

/** 静的自己登録を持つ TU の末尾に置く(この TU を引き込むためのシンボル)。名前はモジュール接頭辞で一意に。 */
#define ZEN_STATIC_REGISTRATION_TU(TuName) \
	extern "C" void ZenStaticRegistrationTu_##TuName(void); \
	extern "C" void ZenStaticRegistrationTu_##TuName(void) {}

/**
* 連鎖付きモジュールアンカー。自己登録 TU が複数あるモジュールで使う:
*   ZEN_PULL_TU_DECLARE(EngineGenerated)
*   ZEN_MODULE_BOILERPLATE_BEGIN(Engine)
*       ZEN_PULL_TU(EngineGenerated)
*   ZEN_MODULE_BOILERPLATE_END()
* アンカー関数の本体から各 TU のシンボルを呼ぶ=リンカが必ず解決する(呼び出しは実行されない。
* アンカー自体が呼ばれることは無く、参照だけが目的)。
*/
#define ZEN_PULL_TU_DECLARE(TuName) \
	extern "C" void ZenStaticRegistrationTu_##TuName(void);

#define ZEN_MODULE_BOILERPLATE_BEGIN(ModuleName) \
	extern "C" void ZenModuleAnchor_##ModuleName(void); \
	extern "C" void ZenModuleAnchor_##ModuleName(void) \
	{

#define ZEN_PULL_TU(TuName) \
		ZenStaticRegistrationTu_##TuName();

/**
* リフレクションの <Module>.generated.cpp を、その TU が定義する**代表型の StaticTypeInfo** の参照で
* 引き込む(生成ファイルに手を入れない=ツール非依存の手書きアンカー)。BEGIN/END の中に書く。
* 型はモジュールの安定した基底型(例: Engine=TransformComponent, UiCore=UiWidget)を選び、
* そのヘッダを include しておくこと。型が un-reflect されるとコンパイルエラーで露見する(無言消失しない)。
*/
#define ZEN_PULL_REFLECTED_TYPES(QualifiedType) \
		(void)&QualifiedType::StaticTypeInfo;

#define ZEN_MODULE_BOILERPLATE_END() \
	}
