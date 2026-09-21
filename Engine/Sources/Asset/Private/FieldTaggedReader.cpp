#include <ZnAsset/FieldTaggedReader.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// ZTFS を読むバイトカーソル(little-endian・境界チェック・粘着エラー)。
		struct FieldCursor final
		{
			const std::byte* p{ nullptr };
			const std::byte* end{ nullptr };
			bool err{ false };

			explicit FieldCursor(Span<const std::byte> s) noexcept : p{ s.data() }, end{ s.data() + s.size() } {}

			[[nodiscard]] size_t Remaining() const noexcept { return static_cast<size_t>(end - p); }

			bool Need(size_t n) noexcept
			{
				if (err || Remaining() < n) { err = true; return false; }
				return true;
			}

			void Bytes(void* out, size_t n) noexcept
			{
				if (!Need(n)) { std::memset(out, 0, n); return; }
				std::memcpy(out, p, n);
				p += n;
			}

			uint8_t U8() noexcept { if (!Need(1)) { return 0; } return static_cast<uint8_t>(*p++); }
			uint16_t U16() noexcept { uint16_t v{}; Bytes(&v, 2); return v; }
			uint32_t U32() noexcept { uint32_t v{}; Bytes(&v, 4); return v; }
			uint64_t U64() noexcept { uint64_t v{}; Bytes(&v, 8); return v; }
			float F32() noexcept { float v{}; Bytes(&v, 4); return v; }
			double F64() noexcept { double v{}; Bytes(&v, 8); return v; }

			// LEB128 unsigned varint(C# Write7BitEncodedInt / Int64、最大 10 バイト)。
			uint64_t Var() noexcept
			{
				uint64_t result{ 0 };
				int shift{ 0 };
				for (int i = 0; i < 10; ++i)
				{
					if (!Need(1)) { return 0; }
					const uint8_t b{ static_cast<uint8_t>(*p++) };
					result |= static_cast<uint64_t>(b & 0x7Fu) << shift;
					if ((b & 0x80u) == 0) { return result; }
					shift += 7;
				}
				err = true;
				return 0;
			}
		};

		int64_t FieldUnZigZag(uint64_t u) noexcept
		{
			return static_cast<int64_t>(u >> 1) ^ -static_cast<int64_t>(u & 1u);
		}

		// フィールド名の UTF-8 検証(C# 側 ReadFieldStrict の throwOnInvalidBytes と対称)。
		// overlong・不正継続バイト・サロゲート・U+10FFFF 超えを拒否する。
		bool IsValidUtf8(const std::byte* data, size_t size) noexcept
		{
			size_t i{ 0 };
			while (i < size)
			{
				const uint8_t b0{ static_cast<uint8_t>(data[i]) };
				size_t length{};
				uint32_t code{};
				if (b0 < 0x80u) { i += 1; continue; }
				else if ((b0 & 0xE0u) == 0xC0u) { length = 2; code = b0 & 0x1Fu; }
				else if ((b0 & 0xF0u) == 0xE0u) { length = 3; code = b0 & 0x0Fu; }
				else if ((b0 & 0xF8u) == 0xF0u) { length = 4; code = b0 & 0x07u; }
				else { return false; }
				if (size - i < length) { return false; }
				for (size_t k = 1; k < length; ++k)
				{
					const uint8_t bk{ static_cast<uint8_t>(data[i + k]) };
					if ((bk & 0xC0u) != 0x80u) { return false; }
					code = (code << 6) | (bk & 0x3Fu);
				}
				if ((length == 2 && code < 0x80u) || (length == 3 && code < 0x800u) || (length == 4 && code < 0x10000u))
				{
					return false; // overlong
				}
				if (code > 0x10FFFFu || (code >= 0xD800u && code <= 0xDFFFu))
				{
					return false; // 範囲外 / サロゲート
				}
				i += length;
			}
			return true;
		}
	}

	// FieldTaggedValue の private を触る parser(ヘッダで friend 宣言済み)。DLL 越境しない(この TU 内のみ)。
	struct FieldTaggedParser final
	{
		// value bytes(境界を絞った sub-cursor)を wire に従って読む。String/Bytes は length が長さを兼ねる。
		static void Value(FieldCursor& c, FieldWire wire, FieldTaggedValue& v)
		{
			v._wire = wire;
			switch (wire)
			{
			case FieldWire::Null: break;
			case FieldWire::Bool: v._bool = c.U8() != 0; break;
			case FieldWire::VarIntSigned: v._int = FieldUnZigZag(c.Var()); break;
			case FieldWire::VarIntUnsigned: v._uint = c.Var(); break;
			case FieldWire::Fixed32: v._single = c.F32(); break;
			case FieldWire::Fixed64: v._double = c.F64(); break;
			case FieldWire::String:
				v._string.assign(reinterpret_cast<const char8_t*>(c.p), c.Remaining());
				c.p = c.end;
				break;
			case FieldWire::Bytes:
				v._bytes.assign(c.p, c.end);
				c.p = c.end;
				break;
			case FieldWire::AssetRef:
			case FieldWire::ObjectRef: // 同じ 16B(entityId u64 + componentId u64)
				if (c.Remaining() != 16) { c.err = true; break; } // 16B 固定(Low u64 + High u64 LE)
				v._refLow = c.U64();
				v._refHigh = c.U64();
				break;
			case FieldWire::Float2:
				if (c.Remaining() != 8) { c.err = true; break; }
				v._vec[0] = c.F32();
				v._vec[1] = c.F32();
				break;
			case FieldWire::Float3:
				if (c.Remaining() != 12) { c.err = true; break; }
				v._vec[0] = c.F32();
				v._vec[1] = c.F32();
				v._vec[2] = c.F32();
				break;
			case FieldWire::Float4:
				if (c.Remaining() != 16) { c.err = true; break; }
				v._vec[0] = c.F32();
				v._vec[1] = c.F32();
				v._vec[2] = c.F32();
				v._vec[3] = c.F32();
				break;
			case FieldWire::Color32:
			case FieldWire::Guid:
				// 生バイト保持(Color32=4B u8×4 / Guid=16B RFC 4122 big-endian)。サイズはアクセサが検証。
				if (c.Remaining() != (wire == FieldWire::Color32 ? 4u : 16u)) { c.err = true; break; }
				v._bytes.assign(c.p, c.end);
				c.p = c.end;
				break;
			case FieldWire::Struct: Record(c, v); break;
			case FieldWire::Array:
			{
				v._wire = FieldWire::Array;
				const uint64_t count{ c.Var() };
				for (uint64_t i = 0; i < count && !c.err; ++i)
				{
					const FieldWire itemWire{ static_cast<FieldWire>(c.U8()) };
					const uint64_t length{ c.Var() };
					if (c.err || c.Remaining() < length) { c.err = true; break; }
					FieldCursor sub{ Span<const std::byte>{ c.p, static_cast<size_t>(length) } };
					FieldTaggedValue item{};
					Value(sub, itemWire, item);
					if (sub.err) { c.err = true; break; }
					c.p += static_cast<size_t>(length);
					v._items.push_back(std::move(item));
				}
				break;
			}
			default: c.err = true; break; // 未知 wire は field 側で length skip するのでここには来ない
			}
		}

		// record = field*(終端はカーソル末尾)。field は名前キー(v2)。未知 wireType の field は
		// length で skip して保持しない(C# 側と違い再保存しないので skip でよい)。
		// 厳格読み(C# ReadFieldStrict と対称): 不正 UTF-8 名・同一 record 内の同名重複は破損として弾く
		// — 同じバイト列で言語により判定が変わる非対称を作らない。
		static void Record(FieldCursor& c, FieldTaggedValue& v)
		{
			v._wire = FieldWire::Struct;
			while (!c.err && c.Remaining() > 0)
			{
				const uint64_t nameLength{ c.Var() };
				if (c.err || c.Remaining() < nameLength) { c.err = true; break; }
				if (!IsValidUtf8(c.p, static_cast<size_t>(nameLength))) { c.err = true; break; }
				std::u8string name{ reinterpret_cast<const char8_t*>(c.p), static_cast<size_t>(nameLength) };
				c.p += static_cast<size_t>(nameLength);
				for (const auto& existing : v._fields)
				{
					if (existing.first == name) { c.err = true; break; }
				}
				if (c.err) { break; }

				const FieldWire wire{ static_cast<FieldWire>(c.U8()) };
				const uint64_t length{ c.Var() };
				if (c.err || c.Remaining() < length) { c.err = true; break; }

				FieldCursor sub{ Span<const std::byte>{ c.p, static_cast<size_t>(length) } };
				FieldTaggedValue fv{};
				if (wire <= FieldWire::ObjectRef)
				{
					Value(sub, wire, fv);
					if (sub.err) { c.err = true; break; }
				}
				// 未知 wire(> ObjectRef)は skip(fv は Null のまま)。全 field が長さ前置な設計の恩恵。
				c.p += static_cast<size_t>(length);
				v._fields.emplace_back(std::move(name), std::move(fv));
			}
		}
	};

	std::optional<FieldTaggedValue> ParseFieldTagged(Span<const std::byte> payload)
	{
		FieldCursor c{ payload };
		const uint32_t magic{ c.U32() };
		if (c.err || magic != 0x5346545Au) { return std::nullopt; } // 'ZTFS'
		const uint16_t version{ c.U16() };
		if (c.err || version != 2u) { return std::nullopt; }

		FieldTaggedValue root{};
		FieldTaggedParser::Record(c, root);
		if (c.err) { return std::nullopt; }
		return root;
	}
}
