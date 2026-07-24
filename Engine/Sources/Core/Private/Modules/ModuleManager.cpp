#include <ZnCore/Strings/String.h>
#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Misc/Paths.h>
#include <utility>
#include <cstddef>

#if ZEN_PLATFORM_WINDOWS
#include <ZnCore/Windows/WindowsWrapper.h>
#include <ZnCore/Strings/StringCast.h>
#endif

namespace zen
{
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogModule, Info, All);
	ZEN_DEFINE_LOG_CATEGORY(LogModule);

	ModuleManager& ModuleManager::Get()
	{
		static ModuleManager s_instance{};
		return s_instance;
	}

	ModuleManager::~ModuleManager()
	{
		UnloadAll();
	}

	void ModuleManager::DestroyModuleInstance(ModuleEntry& entry)
	{
		if (!entry.instance)
		{
			return;
		}
		if (entry.destroyer)
		{
			entry.destroyer(entry.instance);
		}
		else
		{
			delete entry.instance;
		}
		entry.instance = nullptr;
	}

	ModuleManager::ModuleEntry* ModuleManager::Find(StringView name)
	{
		for (ModuleEntry& entry : _modules)
		{
			if (entry.name == name)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	const ModuleManager::ModuleEntry* ModuleManager::Find(StringView name) const
	{
		for (const ModuleEntry& entry : _modules)
		{
			if (entry.name == name)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	void ModuleManager::RegisterStaticModule(StringView name, ModuleFactory factory)
	{
		if (Find(name))
		{
			return; // 二重登録は無視
		}
		ModuleEntry entry{};
		entry.name = String{ name };
		entry.factory = factory;
		_modules.push_back(std::move(entry));
	}

	IModule* ModuleManager::LoadModule(StringView name)
	{
		if (ModuleEntry* entry{ Find(name) })
		{
			if (entry->instance)
			{
				return entry->instance; // ロード済み
			}
			if (entry->factory)
			{
				// 静的(モノリシック)モジュール。
				entry->instance = entry->factory();
				entry->instance->StartupModule();
				return entry->instance;
			}
		}

#if ZEN_PLATFORM_WINDOWS
		// 未登録ならDLLからのロードを試みる("Zen-<Name>.dll" の InitializeModule)。
		const Path dllPath{
			PathOps::Combine(
				Paths::ExecutableDirectory(),
				String{ u8"Zen-" } + name + u8".dll") };
		const TStringCast<wchar_t> wideName{ StrCast<wchar_t>(dllPath) };
		if (HMODULE dll{ ::LoadLibraryW(wideName.Get()) })
		{
			using InitFn = IModule * (*)(CommandLine*);
			using DestroyFn = void (*)(IModule*);
			const InitFn init{
				reinterpret_cast<InitFn>(
					reinterpret_cast<void*>(::GetProcAddress(dll, "InitializeModule"))) };
			const DestroyFn destroy{
				reinterpret_cast<DestroyFn>(
					reinterpret_cast<void*>(::GetProcAddress(dll, "DestroyModule"))) };
			if (init && destroy)
			{
				ModuleEntry entry{};
				entry.name = String{ name };
				entry.dllHandle = dll;
				entry.destroyer = destroy;
				entry.instance = init(&CommandLine::Get());
				entry.instance->StartupModule();
				_modules.push_back(std::move(entry));
				return _modules.back().instance;
			}
			::FreeLibrary(dll);
		}
#endif

		ZEN_LOG(
			LogModule,
			Warning,
			u8"モジュールをロードできません: {ModuleName}",
			name);
		return nullptr;
	}

	IModule* ModuleManager::GetModule(StringView name) const
	{
		const ModuleEntry* entry{ Find(name) };
		return entry ? entry->instance : nullptr;
	}

	bool ModuleManager::IsModuleLoaded(StringView name) const
	{
		const ModuleEntry* entry{ Find(name) };
		return entry && entry->instance != nullptr;
	}

	void ModuleManager::UnloadModule(StringView name)
	{
		ModuleEntry* entry{ Find(name) };
		if (!entry || !entry->instance)
		{
			return;
		}
		entry->instance->ShutdownModule();
		DestroyModuleInstance(*entry);
#if ZEN_PLATFORM_WINDOWS
		if (entry->dllHandle)
		{
			::FreeLibrary(static_cast<HMODULE>(entry->dllHandle));
			entry->dllHandle = nullptr;
		}
#endif
	}

	void ModuleManager::UnloadAll()
	{
		// 登録の逆順でアンロードする。
		for (size_t i{ _modules.size() }; i-- > 0; )
		{
			if (_modules[i].instance)
			{
				_modules[i].instance->ShutdownModule();
				DestroyModuleInstance(_modules[i]);
			}
#if ZEN_PLATFORM_WINDOWS
			if (_modules[i].dllHandle)
			{
				::FreeLibrary(static_cast<HMODULE>(_modules[i].dllHandle));
				_modules[i].dllHandle = nullptr;
			}
#endif
		}
	}
}
