#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
* ZTFS v2(C# `ZenEditor.Core/Serialization/FieldTaggedSerializer` 出力)の C++ リーダー。
*
* AssetSystemV2 の source payload codec。wire キーは**プロパティ名(UTF-8 文字列)**で、
* [ZnProperty] オプトインの宣言だけから機械生成される(番号採番なし)。多相 Struct は
* 予約フィールド "$type"(schema type name)を先頭に持つ。参照は専用 wire 種別 AssetRef(16B)。
*
* ランタイムは product しか読まない設計のため、この reader の用途は
* ヘッダ RegistryMeta / SceneSync コンポーネント適用 / commandlet / golden fixture テストの最小に留める。
*
* フォーマット(little-endian):
*   [magic u32 'ZTFS'=0x5346545A][version u16=2][record]
*   record = field*(終端は入力の末尾。フィールド名 ordinal 昇順)
*   field  = [nameLen: 7bit-varint][name: UTF-8][wireType: u8][length: 7bit-varint][value bytes]
*   value  = { Bool:1B / VarIntSigned:zigzag-varint / VarIntUnsigned:varint / Fixed32:4B / Fixed64:8B /
*              String:UTF8(長さは field length が兼ねる) / Struct:record 再帰 /
*              Array:(varint count + count×[wireType u8][length varint][bytes]) / Bytes:不透明ブロブ /
*              AssetRef:16B(Low u64 + High u64) /
*              Float2:8B / Float3:12B / Float4:16B(f32 LE 列。Vector/Quaternion(x,y,z,w)/LinearColor(r,g,b,a)) /
*              Color32:4B(u8 r,g,b,a) / Guid:16B(RFC 4122 big-endian) }
* 全フィールドが長さ前置なので、未知 wireType でも length で skip できる。
*
* アクセサはすべて inline(=DLL 越境しても header だけで解決)。実処理(parse)は ParseFieldTagged のみ export。
*/
namespace zen
{
	/** ZTFS v2 の wire 種別(C# ZtfsWire と一致)。 */
	enum class FieldWire : uint8_t
	{
		Null = 0, Bool = 1, VarIntSigned = 2, VarIntUnsigned = 3, Fixed32 = 4,
		Fixed64 = 5, String = 6, Struct = 7, Array = 8, Bytes = 9, AssetRef = 10,
		// first-class 数学型(サイズ固定。不一致は parse エラー)
		Float2 = 11, Float3 = 12, Float4 = 13, Color32 = 14, Guid = 15,
		// オブジェクト参照(Entity / コンポーネント)。16B = entityId u64 + componentId u64。**同期 / cooked 専用**
		// (保存形式では identity の文字列)。id の意味は文脈が決め(エディタのセッション id / cooked local id)、
		// 受け側が実行時ハンドルへ変換する。AssetRef と幅は同じだが意味が違うので wire を分ける
		// (スクリプトの値は型を知らずに運ぶので、wire で見分けられないと変換できない)。
		ObjectRef = 16,
	};

	/** ZTFS のタグ付き値(木)。Struct はフィールド名で、Array は要素で辿る。 */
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

		/** Bytes(不透明ブロブ)。 */
		[[nodiscard]] const std::vector<std::byte>& AsBytes() const noexcept { return _bytes; }

		/** AssetRef(16B 参照)。wire が AssetRef のときだけ true を返し low/high を書く。 */
		[[nodiscard]] bool TryGetAssetRef(uint64_t& outLow, uint64_t& outHigh) const noexcept
		{
			if (_wire != FieldWire::AssetRef) { return false; }
			outLow = _refLow;
			outHigh = _refHigh;
			return true;
		}

		/** ObjectRef(16B)。wire が ObjectRef のときだけ true を返し entityId / componentId を書く。 */
		[[nodiscard]] bool TryGetObjectRef(uint64_t& outEntityId, uint64_t& outComponentId) const noexcept
		{
			if (_wire != FieldWire::ObjectRef) { return false; }
			outEntityId = _refLow;
			outComponentId = _refHigh;
			return true;
		}

		/** Float2/3/4(f32 列)。wire と要素数が一致するときだけ true を返し out へ書く。 */
		[[nodiscard]] bool TryGetFloats(float* out, size_t count) const noexcept
		{
			const size_t expected{
				_wire == FieldWire::Float2 ? size_t{ 2 }
				: _wire == FieldWire::Float3 ? size_t{ 3 }
				: _wire == FieldWire::Float4 ? size_t{ 4 } : size_t{ 0 } };
			if (expected == 0 || expected != count) { return false; }
			for (size_t i = 0; i < count; ++i) { out[i] = _vec[i]; }
			return true;
		}

		/** Color32(u8 r,g,b,a)。wire が Color32 のときだけ true。 */
		[[nodiscard]] bool TryGetColor32(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const noexcept
		{
			if (_wire != FieldWire::Color32 || _bytes.size() != 4) { return false; }
			r = static_cast<uint8_t>(_bytes[0]);
			g = static_cast<uint8_t>(_bytes[1]);
			b = static_cast<uint8_t>(_bytes[2]);
			a = static_cast<uint8_t>(_bytes[3]);
			return true;
		}

		/** Guid(RFC 4122 big-endian の 16B 正準表現)。wire が Guid のときだけ true。 */
		[[nodiscard]] bool TryGetGuidBytes(std::byte (&out)[16]) const noexcept
		{
			if (_wire != FieldWire::Guid || _bytes.size() != 16) { return false; }
			for (size_t i = 0; i < 16; ++i) { out[i] = _bytes[i]; }
			return true;
		}

		/** Struct のフィールドを名前で引く(Struct でない/欠落は nullptr)。 */
		[[nodiscard]] const FieldTaggedValue* Field(std::u8string_view name) const noexcept
		{
			if (_wire != FieldWire::Struct) { return nullptr; }
			for (const auto& kv : _fields)
			{
				if (kv.first == name) { return &kv.second; }
			}
			return nullptr;
		}

		/** Struct の全フィールド(名前, 値)。reflection 駆動の適用(SceneSync 等)が列挙に使う。 */
		[[nodiscard]] const std::vector<std::pair<std::u8string, FieldTaggedValue>>& Fields() const noexcept
		{
			return _fields;
		}

		/** Array の要素(Array でなければ空)。 */
		[[nodiscard]] const std::vector<FieldTaggedValue>& Items() const noexcept { return _items; }

		/** 名前指定フィールドを数値/真偽として取り出す簡易版(型不一致/欠落は false)。 */
		[[nodiscard]] bool TryGetFloat(std::u8string_view name, float& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsNumeric()) { return false; }
			out = f->AsFloat();
			return true;
		}

		[[nodiscard]] bool TryGetDouble(std::u8string_view name, double& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsNumeric()) { return false; }
			out = f->AsDouble();
			return true;
		}

		[[nodiscard]] bool TryGetInt(std::u8string_view name, int64_t& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsIntegral()) { return false; }
			out = f->AsInt();
			return true;
		}

		[[nodiscard]] bool TryGetUInt(std::u8string_view name, uint64_t& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(name) };
			if (f == nullptr || !f->IsIntegral()) { return false; }
			out = f->AsUInt();
			return true;
		}

		[[nodiscard]] bool TryGetBool(std::u8string_view name, bool& out) const noexcept
		{
			const FieldTaggedValue* f{ Field(name) };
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
		uint64_t _refLow{ 0 };                                             // AssetRef
		uint64_t _refHigh{ 0 };
		float _vec[4]{ 0.0f, 0.0f, 0.0f, 0.0f };                           // Float2/3/4
		std::u8string _string{};
		std::vector<std::byte> _bytes{};                                   // Bytes(不透明ブロブ)
		std::vector<std::pair<std::u8string, FieldTaggedValue>> _fields{}; // Struct(名前キー・出現順)
		std::vector<FieldTaggedValue> _items{};                            // Array
	};

	/** ZTFS v2 ペイロードを root record(Struct 値)へ parse する。magic/version 不正・破損は nullopt。 */
	[[nodiscard]] ZNASSET_API std::optional<FieldTaggedValue> ParseFieldTagged(Span<const std::byte> payload);
}
