#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Modules/ModuleBoilerplate.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/Api.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Strings/String.h>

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
// ZEN_IMPLEMENT_MODULE: モジュール実装クラスを ModuleManager に紐づける。
//   モノリシック: 静的registrarで名前→ファクトリを登録(このregistrarがTUのアンカーにもなる)。
//   DLL:        エクスポートされた InitializeModule() を生成する。
// 使い方(モジュールの.cppに1回):
//   ZEN_IMPLEMENT_MODULE(zen::MyModule, MyModule)
//----------------------------------------------------------------------
#if ZEN_MONOLITHIC && !defined(ZEN_DYNAMIC_MODULE)

// 静的registrarのTUはどこからも参照されないため、ZEN_MODULE_BOILERPLATE のアンカーを同じTUに
// 埋め、ビルドシステムの /INCLUDE で確実にリンクさせる(詳細は ModuleBoilerplate.h)。
#define ZEN_IMPLEMENT_MODULE(ImplClass, ModuleName)                                                  \
	ZEN_MODULE_BOILERPLATE(ModuleName)                                                               \
	namespace zen_modules                                                                            \
	{                                                                                                \
		static ::zen::IModule* ZenCreateModule_##ModuleName() { return new ImplClass(); }            \
		struct ZenModuleRegistrar_##ModuleName final                                                 \
		{                                                                                            \
			ZenModuleRegistrar_##ModuleName()                                                        \
			{                                                                                        \
				::zen::ModuleManager::Get().RegisterStaticModule(                                     \
					reinterpret_cast<const char8_t*>(#ModuleName), &ZenCreateModule_##ModuleName);     \
			}                                                                                        \
		};                                                                                           \
		static const ZenModuleRegistrar_##ModuleName g_zenModuleRegistrar_##ModuleName{};            \
	}

#else // DLLモジュール

// DLL は自オブジェクトを直接リンクするのでアンカー不要だが、同名モジュールが static lib になる
// 構成(モノリシック)と /INCLUDE の解決を揃えるため、アンカーはどちらの変種でも定義する。
#define ZEN_IMPLEMENT_MODULE(ImplClass, ModuleName)                                                  \
	ZEN_MODULE_BOILERPLATE(ModuleName)                                                               \
	ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()                                                          \
	extern "C" __declspec(dllexport) ::zen::IModule* InitializeModule(::zen::CommandLine* commandLine) \
	{                                                                                                \
		::zen::CommandLine::SetSharedInstanceForDynamicModule(commandLine);                          \
		return new ImplClass();                                                                      \
	}                                                                                                \
	extern "C" __declspec(dllexport) void DestroyModule(::zen::IModule* module) { delete module; }

#endif
