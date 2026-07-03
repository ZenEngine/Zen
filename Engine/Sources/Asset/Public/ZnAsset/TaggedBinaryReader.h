#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/**
* ZTBS(C# `ZenEditor.Core/Serialization/TaggedBinarySerializer` 出力)の C++ リーダー。
*
* 目的: **C# の tagged payload を C++ から直接読む**(以前は「生バイト固定形式で回避」していた根本を治す)。
* ZTBS は Kind バイトで値の形を自己記述するため、型スキーマ無しで「フィールド名→値」で読める。
* C# は型名を書かない(宣言型で復元)が、ランタイムは必要なフィールドだけ名前で取り出せばよく、
* スキーマ進化・フィールド順・未知フィールドに強い(未知は length で skip)。
*
* フォーマット(little-endian):
*   [magic u32 'ZTBS'=0x5342545A][version u16=2]
*   [nameTable: 7bit-varint count, count×(7bit-varint 長 + UTF8)]
*   [root object]
*   object = 7bit-varint fieldCount, field×(7bit-varint nameIndex, 7bit-varint length, value(length バイト))
*   value  = [Kind u8] + { Bool:1B / Int,Enum:zigzag-varint / UInt:varint / Single:4B / Double:8B /
*                          String:(varint 長+UTF8) / Object:再帰 / Array:(varint count + count×value) }
*
* アクセサはすべて inline(=DLL 越境しても header だけで解決)。実処理(parse)は ParseTaggedBinary のみ export。
*/
namespace zen
{
	/** ZTBS の値種別(C# Kind と一致)。 */
	enum class TaggedKind : uint8_t
	{
		Null = 0, Bool = 1, Int = 2, UInt = 3, Single = 4,
		Double = 5, String = 6, Enum = 7, Object = 8, Array = 9,
	};

	/** ZTBS のタグ付き値(木)。Object はフィールド名で、Array は要素で辿る。 */
	class TaggedValue final
	{
	public:
		[[nodiscard]] TaggedKind Kind() const noexcept { return _kind; }
		[[nodiscard]] bool IsNull() const noexcept { return _kind == TaggedKind::Null; }

		[[nodiscard]] bool AsBool(bool def = false) const noexcept { return _kind == TaggedKind::Bool ? _bool : def; }

		[[nodiscard]] int64_t AsInt(int64_t def = 0) const noexcept
		{
			switch (_kind)
			{
			case TaggedKind::Int:
			case TaggedKind::Enum: return _int;
			case TaggedKind::UInt: return static_cast<int64_t>(_uint);
			default: return def;
			}
		}

		[[nodiscard]] uint64_t AsUInt(uint64_t def = 0) const noexcept
		{
			switch (_kind)
			{
			case TaggedKind::UInt: return _uint;
			case TaggedKind::Int:
			case TaggedKind::Enum: return static_cast<uint64_t>(_int);
			default: return def;
			}
		}

		[[nodiscard]] float AsFloat(float def = 0.0f) const noexcept
		{
			switch (_kind)
			{
			case TaggedKind::Single: return _single;
			case TaggedKind::Double: return static_cast<float>(_double);
			case TaggedKind::Int:
			case TaggedKind::Enum: return static_cast<float>(_int);
			case TaggedKind::UInt: return static_cast<float>(_uint);
			default: return def;
			}
		}

		[[nodiscard]] double AsDouble(double def = 0.0) const noexcept
		{
			switch (_kind)
			{
			case TaggedKind::Double: return _double;
			case TaggedKind::Single: return static_cast<double>(_single);
			case TaggedKind::Int:
			case TaggedKind::Enum: return static_cast<double>(_int);
			case TaggedKind::UInt: return static_cast<double>(_uint);
			default: return def;
			}
		}

		[[nodiscard]] const std::u8string& AsString() const noexcept { return _string; }

		/** Object のフィールドを名前で引く(Object でない/欠落は nullptr)。 */
		[[nodiscard]] const TaggedValue* Field(const char8_t* name) const noexcept
		{
			if (_kind != TaggedKind::Object) { return nullptr; }
			for (const auto& kv : _fields)
			{
				if (kv.first == name) { return &kv.second; }
			}
			return nullptr;
		}

		/** Array の要素(Array でなければ空)。 */
		[[nodiscard]] const std::vector<TaggedValue>& Items() const noexcept { return _items; }

		/** 名前付きフィールドを数値/真偽として取り出す簡易版(型不一致/欠落は false)。 */
		[[nodiscard]] bool TryGetFloat(const char8_t* name, float& out) const noexcept
		{
			const TaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsNumeric()) { return false; }
			out = f->AsFloat();
			return true;
		}

		[[nodiscard]] bool TryGetDouble(const char8_t* name, double& out) const noexcept
		{
			const TaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsNumeric()) { return false; }
			out = f->AsDouble();
			return true;
		}

		[[nodiscard]] bool TryGetInt(const char8_t* name, int64_t& out) const noexcept
		{
			const TaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsIntegral()) { return false; }
			out = f->AsInt();
			return true;
		}

		[[nodiscard]] bool TryGetUInt(const char8_t* name, uint64_t& out) const noexcept
		{
			const TaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsIntegral()) { return false; }
			out = f->AsUInt();
			return true;
		}

		[[nodiscard]] bool TryGetBool(const char8_t* name, bool& out) const noexcept
		{
			const TaggedValue* f{ Field(name) };
			if (f == nullptr || f->_kind != TaggedKind::Bool) { return false; }
			out = f->_bool;
			return true;
		}

	private:
		[[nodiscard]] bool IsIntegral() const noexcept
		{
			return _kind == TaggedKind::Int || _kind == TaggedKind::UInt || _kind == TaggedKind::Enum;
		}
		[[nodiscard]] bool IsNumeric() const noexcept
		{
			return IsIntegral() || _kind == TaggedKind::Single || _kind == TaggedKind::Double;
		}

		friend struct TaggedParser;
		TaggedKind _kind{ TaggedKind::Null };
		bool _bool{ false };
		int64_t _int{ 0 };
		uint64_t _uint{ 0 };
		float _single{ 0.0f };
		double _double{ 0.0 };
		std::u8string _string{};
		std::vector<std::pair<std::u8string, TaggedValue>> _fields{}; // Object
		std::vector<TaggedValue> _items{};                            // Array
	};

	/** ZTBS ペイロードを root object の値へ parse する。magic/version 不正・破損は nullopt。 */
	[[nodiscard]] ZNASSET_API std::optional<TaggedValue> ParseTaggedBinary(Span<const std::byte> payload);
}
