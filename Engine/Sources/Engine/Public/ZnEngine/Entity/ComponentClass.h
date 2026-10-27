#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Containers/StringView.h>
#include <string>

namespace zen
{
	class EntityComponent;
	class TypeInfo;

	/**
	* 部品の型(Docs/Design/EntityCreationAndValues.md)。Zen の部品の型は 2 系統ある: C++ の reflection 型(`TypeInfo`)と
	* managed のスクリプト型(実体は ScriptComponent のアンカー + managed のインスタンス)。UE がブループリントのクラスも
	* `UClass` で表すのと同じく、両方をこの 1 つの値で表し、作る入口(`Entity::CreateComponent`)はこの値だけを受け取る。
	* 名前からの解決は型の登録簿の仕事(<see cref="FindComponentClass"/>。UE の FindObject&lt;UClass&gt; / C# の Type.GetType)。
	*/
	struct ComponentClass final
	{
		const TypeInfo* native{ nullptr }; // C++ の型(script と排他)
		std::u8string script{};            // managed の型の完全名(native が無いとき)

		ComponentClass() = default;
		/** C++ の型(`&T::StaticTypeInfo()`)。暗黙変換 = 既存の CreateComponent(&T::StaticTypeInfo()) がそのまま通る。 */
		ComponentClass(const TypeInfo* type) noexcept : native{ type } {}
		/** managed のスクリプト型。 */
		[[nodiscard]] static ComponentClass Script(StringView typeName)
		{
			ComponentClass result{};
			result.script.assign(typeName.GetData(), typeName.Len());
			return result;
		}

		[[nodiscard]] bool IsScript() const noexcept { return native == nullptr && !script.empty(); }
		[[nodiscard]] bool IsValid() const noexcept { return native != nullptr || !script.empty(); }
		[[nodiscard]] bool operator==(const ComponentClass& other) const noexcept = default;
	};

	/**
	* 名前 → 部品の型。C++ の reflection に名前があればその型、無ければ managed のスクリプト型とみなす(スクリプトの型はエディタの
	* schema とゲームアセンブリにだけある。ゲームアセンブリの後着・知らない型でもアンカーは作れ、値を失わない)。空の名前は無効。
	*/
	[[nodiscard]] ZNENGINE_API ComponentClass FindComponentClass(StringView typeName);

	/** 付いている部品の型(スクリプトのアンカーはそのスクリプト型)。同じ型の部品を作り直す・型を比べるときに使う。 */
	[[nodiscard]] ZNENGINE_API ComponentClass ComponentClassOf(const EntityComponent& component);
}
