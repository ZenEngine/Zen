#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Hal/PreprocessorHelper.h>
#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Modules/ModuleBoilerplate.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/Api.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Unattended.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	/** 静的(モノリシック)モジュール用のインスタンス生成関数。 */
	using ModuleFactory = IModule* (*)();
	using ModuleDestroyer = void (*)(IModule*);

	/**
	* モジュールのロード/取得/アンロードを管理する。
	*
	* 2系統のモジュールを同じAPIで扱う:
	* - **静的(モノリシック)**: ZEN_IMPLEMENT_MODULE の静的registrarが RegisterStaticModule で
	*   名前→ファクトリを登録しておく。LoadModuleでファクトリ生成 + StartupModule。
	* - **DLL**: LoadModuleが "Zen-<Name>.dll" をロードし、エクスポートされた InitializeModule() を呼ぶ。
	*
	* スレッド: ゲームスレッド前提([[rhi-threading-model]])。防御的ロックは置かない。
	*/
	class ZNCORE_API ModuleManager final
	{
	public:
		static ModuleManager& Get();

		/** 静的モジュールの登録(ZEN_IMPLEMENT_MODULE が起動時に呼ぶ)。生成はLoadModureまで遅延。 */
		void RegisterStaticModule(StringView name, ModuleFactory factory);

		/** 名前でロードする(未ロードなら生成しStartupModule)。成功でIModule*、失敗でnullptr。 */
		IModule* LoadModule(StringView name);

		[[nodiscard]] IModule* GetModule(StringView name) const;
		[[nodiscard]] bool IsModuleLoaded(StringView name) const;

		/** ShutdownModuleを呼びインスタンスを破棄する(DLLならアンロード)。 */
		void UnloadModule(StringView name);

		/** 登録の逆順で全モジュールをアンロードする(終了時)。 */
		void UnloadAll();

	private:
		ModuleManager() = default;
		~ModuleManager();
		ModuleManager(const ModuleManager&) = delete;
		ModuleManager& operator=(const ModuleManager&) = delete;

		struct ModuleEntry final
		{
			String name{};
			ModuleFactory factory{ nullptr };       // 静的モジュールの生成関数(DLLならnullptr)
			ModuleDestroyer destroyer{ nullptr };   // DLL側でインスタンスを破棄する関数
			IModule* instance{ nullptr };           // ロード済みインスタンス(未ロードならnull)
			void* dllHandle{ nullptr };             // DLLハンドル(静的モジュールならnull)
		};

		static void DestroyModuleInstance(ModuleEntry& entry);
		[[nodiscard]] ModuleEntry* Find(StringView name);
		[[nodiscard]] const ModuleEntry* Find(StringView name) const;

		std::vector<ModuleEntry> _modules{}; // 数は少ないので線形探索で十分
	};
}

//----------------------------------------------------------------------
// ZEN_IMPLEMENT_MODULE / ZEN_IMPLEMENT_APPLICATION: **全モジュール・全バイナリに 1 回ずつ置く**規約。
// これ 1 つで「モジュール登録」「静的リンクアンカー」「メモリオーバーライド」が揃う(手書きで散らさない):
//   - 登録:   モノリシックは静的 registrar で名前→ファクトリを登録、動的モジュール(ZEN_DYNAMIC_MODULE)は
//             エクスポートされた InitializeModule() を生成する。
//   - アンカー: ZenModuleAnchor_<Name>。ビルドシステムが static lib 依存ごと、およびバイナリ自身に
//             /INCLUDE を発行するので、置き忘れは LNK2001 で即露見する(ModuleBoilerplate.h)。
//   - メモリ:  global new/delete を zen::Memory(単一共有ヒープ)へ流す定義は「最終バイナリに 1 回」が真実。
//             DLL としてビルドされるときだけ(ビルドシステムが ZEN_MODULE_DLL_EXPORTS を定義する)展開し、
//             static lib のときは何も出さない(EXE 側の ZEN_IMPLEMENT_APPLICATION が持つ)。
//             ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES() を直接書かないこと(二重定義=LNK2005)。
//   - 無人実行: CRT もバイナリごとに静的リンクなので、同じ「最終バイナリに 1 回」でそのバイナリの CRT 設定関数を
//             登録する(EnableUnattendedMode が全バイナリの abort()/_ASSERT 窓を止めるため。Unattended.h)。
// 使い方:
//   ZEN_IMPLEMENT_MODULE(zen::MyModule, MyModule)              // <Module>Module.cpp に 1 回
//   ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, Json)         // 起動フック不要なモジュール
//   ZEN_IMPLEMENT_MODULE_BEGIN(zen::DefaultModuleImpl, Engine) // 自己登録 TU を連鎖参照するモジュール
//       ZEN_PULL_TU(EngineCommandlet)
//   ZEN_IMPLEMENT_MODULE_END()
//   ZEN_IMPLEMENT_APPLICATION(CoreTests)                       // EXE(テスト/ツール/Entry)の Main.cpp に 1 回
//----------------------------------------------------------------------
#if defined(ZEN_MODULE_DLL_EXPORTS)
#define ZEN_MODULE_BINARY_MEMORY_OVERRIDES() ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#define ZEN_MODULE_BINARY_UNATTENDED_HOOK() ZEN_IMPLEMENT_BINARY_UNATTENDED_HOOK()
#else
#define ZEN_MODULE_BINARY_MEMORY_OVERRIDES()
#define ZEN_MODULE_BINARY_UNATTENDED_HOOK()
#endif

#if ZEN_MONOLITHIC && !defined(ZEN_DYNAMIC_MODULE)

// 静的登録: registrar の TU はどこからも参照されないため、アンカーを同じ TU に埋めて /INCLUDE で取り込ませる。
#define ZEN_MODULE_REGISTRATION(ImplClass, ModuleName)                                              \
	namespace zen_modules                                                                              \
	{                                                                                                  \
		static ::zen::IModule* ZenCreateModule_##ModuleName() { return new ImplClass(); }                 \
		struct ZenModuleRegistrar_##ModuleName final                                                      \
		{                                                                                                 \
			ZenModuleRegistrar_##ModuleName()                                                                \
			{                                                                                                \
				::zen::ModuleManager::Get().RegisterStaticModule(                                               \
					reinterpret_cast<const char8_t*>(#ModuleName), &ZenCreateModule_##ModuleName);                 \
			}                                                                                                \
		};                                                                                                \
		static const ZenModuleRegistrar_##ModuleName g_zenModuleRegistrar_##ModuleName{};                 \
	}

#else // 動的モジュール(プラグイン DLL): ModuleManager::LoadModule が InitializeModule() を呼ぶ

#define ZEN_MODULE_REGISTRATION(ImplClass, ModuleName)                                              \
	extern "C" __declspec(dllexport) ::zen::IModule* InitializeModule(::zen::CommandLine* commandLine) \
	{                                                                                                  \
		::zen::CommandLine::SetSharedInstanceForDynamicModule(commandLine);                               \
		return new ImplClass();                                                                           \
	}                                                                                                  \
	extern "C" __declspec(dllexport) void DestroyModule(::zen::IModule* module) { delete module; }

#endif

#define ZEN_IMPLEMENT_MODULE(ImplClass, ModuleName)                                                 \
	ZEN_MODULE_BINARY_MEMORY_OVERRIDES()                                                               \
	ZEN_MODULE_BINARY_UNATTENDED_HOOK()                                                                \
	ZEN_MODULE_REGISTRATION(ImplClass, ModuleName)                                                     \
	ZEN_MODULE_BOILERPLATE(ModuleName)

#define ZEN_IMPLEMENT_MODULE_BEGIN(ImplClass, ModuleName)                                           \
	ZEN_MODULE_BINARY_MEMORY_OVERRIDES()                                                               \
	ZEN_MODULE_BINARY_UNATTENDED_HOOK()                                                                \
	ZEN_MODULE_REGISTRATION(ImplClass, ModuleName)                                                     \
	ZEN_MODULE_BOILERPLATE_BEGIN(ModuleName)

#define ZEN_IMPLEMENT_MODULE_END() ZEN_MODULE_BOILERPLATE_END()

// D3D12 Agility SDK の宣言。D3D12 ローダーは **プロセスの EXE** のエクスポートしか見ない(DLL に置くと無視され
// inbox の D3D12 になる)ので、EXE 側の ZEN_IMPLEMENT_APPLICATION が持つ。値は AgilitySDK.sharpmake.cs が
// define で配り、同じ値で .\D3D12\ へ D3D12Core.dll 等をコピーする。D3D12 を使わない EXE に付いても無害。
#if defined(_WIN32) && defined(ZEN_D3D12_AGILITY_SDK_VERSION) && defined(ZEN_D3D12_AGILITY_SDK_DIR)
#define ZEN_IMPLEMENT_D3D12_AGILITY_EXPORTS()                                                       \
	extern "C" { __declspec(dllexport) extern const ::uint32_t D3D12SDKVersion =ZEN_D3D12_AGILITY_SDK_VERSION; } \
	extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = ".\\" ZEN_STRINGIZE(ZEN_D3D12_AGILITY_SDK_DIR) "\\"; }
#else
#define ZEN_IMPLEMENT_D3D12_AGILITY_EXPORTS()
#endif

// EXE の Main.cpp に 1 回。EXE は必ず最終バイナリなのでメモリオーバーライドを無条件に持つ。
#define ZEN_IMPLEMENT_APPLICATION(AppName)                                                          \
	ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()                                                            \
	ZEN_IMPLEMENT_BINARY_UNATTENDED_HOOK()                                                             \
	ZEN_IMPLEMENT_D3D12_AGILITY_EXPORTS()                                                              \
	ZEN_MODULE_BOILERPLATE(AppName)
