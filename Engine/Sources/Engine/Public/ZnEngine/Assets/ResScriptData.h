#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace zen
{
	/**
	* ScriptData 資産(Resource 層・**純 CPU データ**。Docs/Design/ScriptData.md §4)。C# のクラスで形を決めるデータで、
	* C++ は型名と値のバイト列を持つだけ(解釈しない)。C# が native API で受け取ってインスタンスを作る。
	* ResourceManager に載るので、ロード状態・依存(値が参照する Prefab 等)の読み込み・cook 結果の版照合は他の資産と同じ。
	*/
	class ResScriptData final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.ScriptData");

		/** cooked product を開いて型名と値を指す(版不一致・破損は false = 再 cook 対象)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** クラスの正典名(C# の完全名)。 */
		[[nodiscard]] std::u8string_view TypeName() const noexcept
		{
			return _owned ? std::u8string_view{ _ownedTypeName } : _typeName;
		}

		/** [ZnProperty] フィールドの値(ZTFS v2)。 */
		[[nodiscard]] Span<const std::byte> Values() const noexcept
		{
			return _owned ? Span<const std::byte>{ _ownedValues.data(), _ownedValues.size() } : _values;
		}

		/** 内容を直接与える(テスト / 手組み用。cooked product を経ない)。 */
		ZNENGINE_API void SetData(std::u8string typeName, std::vector<std::byte> values);

	private:
		std::u8string_view _typeName{};
		Span<const std::byte> _values{};
		// SetData で与えた内容(cooked のときは使わず、上の view が product を指す)。Resource はムーブされるので
		// 自前の文字列への view は持たない(短い文字列はムーブで置き場所が変わる)=読むたびに所有側から作る。
		bool _owned{ false };
		std::u8string _ownedTypeName{};
		std::vector<std::byte> _ownedValues{};
	};
}
