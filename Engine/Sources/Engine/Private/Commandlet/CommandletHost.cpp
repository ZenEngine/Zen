#include <ZnCore/Strings/String.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnEngine/Commandlet/Commandlet.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <new>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogCommandlet, Info, All);

		constexpr StringView kCommandletSuffix{ u8"Commandlet" };

		// 型名そのもの、または "Commandlet" を省いた名前で一致する。
		[[nodiscard]] bool MatchesName(StringView requested, StringView typeName) noexcept
		{
			if (requested == typeName)
			{
				return true;
			}
			if (typeName.EndsWith(kCommandletSuffix) && typeName.Len() > kCommandletSuffix.Len())
			{
				return requested == typeName.Left(typeName.Len() - kCommandletSuffix.Len());
			}
			return false;
		}

		// Commandlet 派生かつ Commandlet 自身(抽象)ではない=実体化候補。
		// IsChildOf は自身を含む(反射的)ため、基底自身は先頭の比較で除外する。
		[[nodiscard]] bool IsConcreteCommandlet(const TypeInfo& type) noexcept
		{
			return &type != &Commandlet::StaticTypeInfo() && type.IsChildOf(Commandlet::StaticTypeInfo());
		}
	}

	int CommandletHost::Run(const StringView name, const CommandLine& args)
	{
		if (name == StringView{ u8"help" } || name == StringView{ u8"list" })
		{
			List();
			return 0;
		}

		const TypeInfo* found{ nullptr };
		for (const TypeInfo* type : TypeRegistry::Get().GetAllTypes())
		{
			if (IsConcreteCommandlet(*type) && MatchesName(name, type->GetName()))
			{
				found = type;
				break;
			}
		}

		if (found == nullptr)
		{
			ZEN_LOG(LogCommandlet, Error, u8"コマンドレットが見つかりません: '{Name}'(--run=help で一覧)", name);
			return kNotFound;
		}
		if (!found->CanConstruct())
		{
			ZEN_LOG(LogCommandlet, Error, u8"コマンドレット '{Name}' はデフォルト構築できません", found->GetName());
			return kNotConstructible;
		}

		// 構築 → 実行 → 破棄。単一継承(基底オフセット0)前提で Commandlet* へ。
		void* const storage{ ::operator new(found->GetSize()) };
		found->ConstructAt(storage);
		Commandlet* const commandlet{ static_cast<Commandlet*>(storage) };

		ZEN_LOG(LogCommandlet, Info, u8"コマンドレット '{Name}' を実行します", found->GetName());
		const int exitCode{ commandlet->Run(args) };

		found->DestructAt(storage);
		::operator delete(storage);
		return exitCode;
	}

	void CommandletHost::List()
	{
		ZEN_LOG(LogCommandlet, Info, u8"利用可能なコマンドレット:");
		for (const TypeInfo* type : TypeRegistry::Get().GetAllTypes())
		{
			if (IsConcreteCommandlet(*type))
			{
				ZEN_LOG(LogCommandlet, Info, u8"  {Name}", type->GetName());
			}
		}
	}
}
