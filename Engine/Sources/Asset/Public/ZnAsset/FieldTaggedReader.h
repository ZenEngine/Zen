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
* ZTFS(C# `ZenEditor.Core/Serialization/FieldTaggedSerializer` 出力)の C++ リーダー。
*
* AssetSystemV2 §4 の source payload codec。ZTBS(TaggedBinaryReader)の後継で、
* wire キーが**フィールド名ではなく永続 FieldId**([ZField(N)] / ZNPROPERTY(Field=N))になった。
* rename 耐性・名前テーブル廃止・FieldId 昇順の決定的直列化が本質的な差分。
*
* ランタイムは product しか読まない設計のため、この reader の用途は
* commandlet/検証ツール/golden fixture テストの最小に留める(§11 Open Question 4)。
*
* フォーマット(little-endian):
*   [magic u32 'ZTFS'=0x5346545A][version u16=1][record]
*   record = field*(終端は入力の末尾。FieldId 昇順)
*   field  = [fieldId: 7bit-varint][wireType: u8][length: 7bit-varint][value bytes(length バイト)]
*   value  = { Bool:1B / VarIntSigned:zigzag-varint / VarIntUnsigned:varint / Fixed32:4B / Fixed64:8B /
*              String:UTF8(長さは field length が兼ねる) / Struct:record 再帰 /
*              Array:(varint count + count×[wireType u8][length varint][bytes]) / Bytes:不透明ブロブ }
* 全フィールドが長さ前置なので、未知 wireType でも length で skip できる。
*
* アクセサはすべて inline(=DLL 越境しても header だけで解決)。実処理(parse)は ParseFieldTagged のみ export。
*/
namespace zen
{
	/** ZTFS の wire 種別(C# Wire と一致)。 */
	enum class FieldWire : uint8_t
	{
		Null = 0, Bool = 1, VarIntSigned = 2, VarIntUnsigned = 3, Fixed32 = 4,
		Fixed64 = 5, String = 6, Struct = 7, Array = 8, Bytes = 9,
	};

	/** ZTFS のタグ付き値(木)。Struct は FieldId で、Array は要素で辿る。 */
	class FieldTaggedValue final
	{
	public:
		[[nodiscard]] FieldWire Wire() const noexcept { return _wire; }
		[[nodiscard]] bool IsNull() const noexcept { return _wire == FieldWire::Null; }

		[[nodiscard]] bool AsBool(bool def = false) const noexcept { return _wire == FieldWire::Bool ? _bool : def; }

		[[nodiscard]] int64_t AsInt(int64_t def = 0) const noexcept
		{
			switch (_wire)
			{
			case FieldWire::VarIntSigned: return _int;
			case FieldWire::VarIntUnsigned: return static_cast<int64_t>(_uint);
			default: return def;
			}
		}

		[[nodiscard]] uint64_t AsUInt(uint64_t def = 0) const noexcept
		{
			switch (_wire)
			{
			case FieldWire::VarIntUnsigned: return _uint;
			case FieldWire::VarIntSigned: return static_cast<uint64_t>(_int);
			default: return def;
			}
		}

		[[nodiscard]] float AsFloat(float def = 0.0f) const noexcept
		{
			switch (_wire)
			{
			case FieldWire::Fixed32: return _single;
			case FieldWire::Fixed64: return static_cast<float>(_double);
			case FieldWire::VarIntSigned: return static_cast<float>(_int);
			case FieldWire::VarIntUnsigned: return static_cast<float>(_uint);
			default: return def;
			}
		}

		[[nodiscard]] double AsDouble(double def = 0.0) const noexcept
		{
			switch (_wire)
			{
			case FieldWire::Fixed64: return _double;
			case FieldWire::Fixed32: return static_cast<double>(_single);
			case FieldWire::VarIntSigned: return static_cast<double>(_int);
			case FieldWire::VarIntUnsigned: return static_cast<double>(_uint);
			default: return def;
			}
		}

		[[nodiscard]] const std::u8string& AsString() const noexcept { return _string; }

		/** Bytes(adapter 符号化の不透明ブロブ。AssetId は 16B = Low u64 + High u64)。 */
		[[nodiscard]] const std::vector<std::byte>& AsBytes() const noexcept { return _bytes; }

		/** Struct のフィールドを FieldId で引く(Struct でない/欠落は nullptr)。 */
		[[nodiscard]] const FieldTaggedValue* Field(uint32_t fieldId) const noexcept
		{
			if (_wire != FieldWire::Struct) { return nullptr; }
			for (const auto& kv : _fields)
			{
				if (kv.first == fieldId) { return &kv.second; }
			}
			return nullptr;
		}

		/** Array の要素(Array でなければ空)。 */
		[[nodiscard]] const std::vector<FieldTaggedValue>& Items() const noexcept { return _items; }

		/** FieldId 指定フィールドを数値/真偽として取り出す簡易版(型不一致/欠落は false)。 */
		[[nodiscard]] bool TryGetFloat(uint32_t fieldId, float& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(fieldId) };
			if (f == nullptr || !f->IsNumeric()) { return false; }
			out = f->AsFloat();
			return true;
		}

		[[nodiscard]] bool TryGetDouble(uint32_t fieldId, double& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(fieldId) };
			if (f == nullptr || !f->IsNumeric()) { return false; }
			out = f->AsDouble();
			return true;
		}

		[[nodiscard]] bool TryGetInt(uint32_t fieldId, int64_t& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(fieldId) };
			if (f == nullptr || !f->IsIntegral()) { return false; }
			out = f->AsInt();
			return true;
		}

		[[nodiscard]] bool TryGetUInt(uint32_t fieldId, uint64_t& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(fieldId) };
			if (f == nullptr || !f->IsIntegral()) { return false; }
			out = f->AsUInt();
			return true;
		}

		[[nodiscard]] bool TryGetBool(uint32_t fieldId, bool& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(fieldId) };
			if (f == nullptr || f->_wire != FieldWire::Bool) { return false; }
			out = f->_bool;
			return true;
		}

	private:
		[[nodiscard]] bool IsIntegral() const noexcept
		{
			return _wire == FieldWire::VarIntSigned || _wire == FieldWire::VarIntUnsigned;
		}
		[[nodiscard]] bool IsNumeric() const noexcept
		{
			return IsIntegral() || _wire == FieldWire::Fixed32 || _wire == FieldWire::Fixed64;
		}

		friend struct FieldTaggedParser;
		FieldWire _wire{ FieldWire::Null };
		bool _bool{ false };
		int64_t _int{ 0 };
		uint64_t _uint{ 0 };
		float _single{ 0.0f };
		double _double{ 0.0 };
		std::u8string _string{};
		std::vector<std::byte> _bytes{};                              // Bytes(不透明ブロブ)
		std::vector<std::pair<uint32_t, FieldTaggedValue>> _fields{}; // Struct(FieldId 昇順)
		std::vector<FieldTaggedValue> _items{};                       // Array
	};

	/** ZTFS ペイロードを root record(Struct 値)へ parse する。magic/version 不正・破損は nullopt。 */
	[[nodiscard]] ZNASSET_API std::optional<FieldTaggedValue> ParseFieldTagged(Span<const std::byte> payload);
}
