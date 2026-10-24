#pragma once
#include <ZnAsset/FieldTaggedReader.h> // FieldWire(wire 種別は読み手と共有)
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

/**
* ZTFS v2 の C++ ライター(フォーマットは FieldTaggedReader.h。C# `StructValueTaggedCodec` の書き出しと同じ wire)。
*
* 用途はランタイム → エディタの値の書き戻し(ビューポートでの編集結果をエディタの値モデルへ戻す)。
* 1 レコード = フィールドの列で、**名前 ordinal 昇順で書く**のは呼び出し側の責任(C# 側と同じ決定性)。
* 値のバイト列は長さ前置なので、入れ子(Struct / Array)は別の FieldTaggedWriter で組んでから Bytes を渡す。
*
* 全部 inline(ヘッダだけで完結 = DLL 越境の export 不要)。
*/
namespace zen
{
	class FieldTaggedWriter final
	{
	public:
		/** 'ZTFS' + version 2 のヘッダを書く(document の先頭 1 回。入れ子のレコードには書かない)。 */
		void WriteHeader()
		{
			WriteRaw(uint32_t{ 0x5346545Au });
			WriteRaw(uint16_t{ 2 });
		}

		/** field = [nameLen varint][name][wire u8][length varint][value]。 */
		void WriteField(const std::u8string_view name, const FieldWire wire, const Span<const std::byte> value)
		{
			WriteVarUInt(name.size());
			WriteBytes(reinterpret_cast<const std::byte*>(name.data()), name.size());
			WriteRaw(static_cast<uint8_t>(wire));
			WriteVarUInt(value.size());
			WriteBytes(value.data(), value.size());
		}

		/** Array の中身 = [count varint] + count × [wire u8][length varint][value]。 */
		void WriteArrayCount(const size_t count) { WriteVarUInt(count); }
		void WriteArrayItem(const FieldWire wire, const Span<const std::byte> value)
		{
			WriteRaw(static_cast<uint8_t>(wire));
			WriteVarUInt(value.size());
			WriteBytes(value.data(), value.size());
		}

		//--- 値そのもの(field / array item の value 部分を組むとき)
		void WriteBool(const bool value) { WriteRaw(static_cast<uint8_t>(value ? 1 : 0)); }
		void WriteZigZag(const int64_t value)
		{
			WriteVarUInt((static_cast<uint64_t>(value) << 1) ^ static_cast<uint64_t>(value >> 63));
		}
		void WriteFixed32(const float value) { WriteRaw(value); }
		void WriteFixed64(const double value) { WriteRaw(value); }
		void WriteUInt64(const uint64_t value) { WriteRaw(value); }
		void WriteBytes(const std::byte* data, const size_t size)
		{
			if (size != 0)
			{
				_bytes.insert(_bytes.end(), data, data + size);
			}
		}

		/** LEB128 unsigned varint(C# Write7BitEncodedInt64 と同じ)。 */
		void WriteVarUInt(uint64_t value)
		{
			while (value >= 0x80u)
			{
				_bytes.push_back(static_cast<std::byte>((value & 0x7Fu) | 0x80u));
				value >>= 7;
			}
			_bytes.push_back(static_cast<std::byte>(value));
		}

		[[nodiscard]] Span<const std::byte> Bytes() const noexcept { return Span<const std::byte>{ _bytes.data(), _bytes.size() }; }
		[[nodiscard]] std::vector<std::byte> TakeBytes() noexcept { return std::move(_bytes); }

	private:
		template<typename T>
		void WriteRaw(const T value)
		{
			// little-endian 前提(読み手・C# と同じ)。
			std::byte raw[sizeof(T)];
			std::memcpy(raw, &value, sizeof(T));
			_bytes.insert(_bytes.end(), raw, raw + sizeof(T));
		}

		std::vector<std::byte> _bytes{};
	};
}
