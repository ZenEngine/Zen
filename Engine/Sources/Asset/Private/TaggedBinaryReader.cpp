#include <ZnAsset/TaggedBinaryReader.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// ZTBS を読むバイトカーソル(little-endian・境界チェック・粘着エラー)。
		struct Cursor final
		{
			const std::byte* p{ nullptr };
			const std::byte* end{ nullptr };
			bool err{ false };

			explicit Cursor(Span<const std::byte> s) noexcept : p{ s.data() }, end{ s.data() + s.size() } {}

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

			// BinaryWriter.Write(string) = varint 長(UTF8 バイト数)+ UTF8 バイト列。
			std::u8string Str() noexcept
			{
				const uint64_t len{ Var() };
				if (err || Remaining() < len) { err = true; return {}; }
				std::u8string s{ reinterpret_cast<const char8_t*>(p), static_cast<size_t>(len) };
				p += len;
				return s;
			}
		};

		int64_t UnZigZag(uint64_t u) noexcept
		{
			return static_cast<int64_t>(u >> 1) ^ -static_cast<int64_t>(u & 1u);
		}
	}

	// TaggedValue の private を触る parser(ヘッダで friend 宣言済み)。DLL 越境しない(この TU 内のみ)。
	struct TaggedParser final
	{
		static void Value(Cursor& c, TaggedKind kind, const std::vector<std::u8string>& names, TaggedValue& v)
		{
			v._kind = kind;
			switch (kind)
			{
			case TaggedKind::Null: break;
			case TaggedKind::Bool: v._bool = c.U8() != 0; break;
			case TaggedKind::Int:
			case TaggedKind::Enum: v._int = UnZigZag(c.Var()); break;
			case TaggedKind::UInt: v._uint = c.Var(); break;
			case TaggedKind::Single: v._single = c.F32(); break;
			case TaggedKind::Double: v._double = c.F64(); break;
			case TaggedKind::String: v._string = c.Str(); break;
			case TaggedKind::Object: Object(c, names, v); break;
			case TaggedKind::Array:
			{
				const uint64_t count{ c.Var() };
				for (uint64_t i = 0; i < count && !c.err; ++i)
				{
					const TaggedKind ek{ static_cast<TaggedKind>(c.U8()) };
					TaggedValue item{};
					Value(c, ek, names, item);
					v._items.push_back(std::move(item));
				}
				break;
			}
			default: c.err = true; break;
			}
		}

		static void Object(Cursor& c, const std::vector<std::u8string>& names, TaggedValue& v)
		{
			v._kind = TaggedKind::Object;
			const uint64_t fieldCount{ c.Var() };
			for (uint64_t i = 0; i < fieldCount && !c.err; ++i)
			{
				const uint64_t nameIndex{ c.Var() };
				const uint64_t length{ c.Var() };
				if (c.err || c.Remaining() < length) { c.err = true; break; }

				// 値は length プレフィックス付き。境界を絞った sub-cursor で読み、必ず length 分だけ本体を進める
				// (未知/読めない値でも skip できる=スキーマ進化に強い)。
				Cursor sub{ Span<const std::byte>{ c.p, static_cast<size_t>(length) } };
				TaggedValue fv{};
				if (length > 0)
				{
					const TaggedKind k{ static_cast<TaggedKind>(sub.U8()) };
					Value(sub, k, names, fv);
				}
				c.p += static_cast<size_t>(length);

				std::u8string name{ nameIndex < names.size() ? names[static_cast<size_t>(nameIndex)] : std::u8string{} };
				v._fields.emplace_back(std::move(name), std::move(fv));
			}
		}
	};

	std::optional<TaggedValue> ParseTaggedBinary(Span<const std::byte> payload)
	{
		Cursor c{ payload };
		const uint32_t magic{ c.U32() };
		if (c.err || magic != 0x5342545Au) { return std::nullopt; } // 'ZTBS'
		const uint16_t version{ c.U16() };
		if (c.err || version != 2u) { return std::nullopt; }

		const uint64_t nameCount{ c.Var() };
		std::vector<std::u8string> names{};
		for (uint64_t i = 0; i < nameCount && !c.err; ++i)
		{
			names.push_back(c.Str());
		}
		if (c.err) { return std::nullopt; }

		TaggedValue root{};
		TaggedParser::Object(c, names, root);
		if (c.err) { return std::nullopt; }
		return root;
	}
}
