#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Logging/Log.h>

#if ZEN_PLATFORM_WINDOWS
#include <ZnCore/Windows/WindowsWrapper.h>
#include <ZnCore/Strings/StringCast.h>
#endif

namespace zen
{
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogModule, Log, All);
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
				return entry->instance.get(); // ロード済み
			}
			if (entry->factory)
			{
				// 静的(モノリシック)モジュール。
				entry->instance.reset(entry->factory());
				entry->instance->StartupModule();
				return entry->instance.get();
			}
		}

#if ZEN_PLATFORM_WINDOWS
		// 未登録ならDLLからのロードを試みる("Zen-<Name>.dll" の InitializeModule)。
		const String dllName{ String{ u8"Zen-" } + name + u8".dll" };
		const TStringCast<wchar_t> wideName{ StrCast<wchar_t>(dllName) };
		if (HMODULE dll{ ::LoadLibraryW(wideName.Get()) })
		{
			using InitFn = IModule * (*)();
			if (auto init{ reinterpret_cast<InitFn>(reinterpret_cast<void*>(::GetProcAddress(dll, "InitializeModule"))) })
			{
				ModuleEntry entry{};
				entry.name = String{ name };
				entry.dllHandle = dll;
				entry.instance.reset(init());
				entry.instance->StartupModule();
				_modules.push_back(std::move(entry));
				return _modules.back().instance.get();
			}
			::FreeLibrary(dll);
		}
#endif

		ZEN_LOG(LogModule, Warning, "モジュールをロードできません: %.*s",
			static_cast<int>(name.Len()), reinterpret_cast<const char*>(name.GetData()));
		return nullptr;
	}

	IModule* ModuleManager::GetModule(StringView name) const
	{
		const ModuleEntry* entry{ Find(name) };
		return entry ? entry->instance.get() : nullptr;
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
		entry->instance.reset();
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
				_modules[i].instance.reset();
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
