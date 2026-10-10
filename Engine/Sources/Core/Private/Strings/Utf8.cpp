#include <ZnCore/Strings/Utf8.h>

#include <cstdint>
#include <cstring>

namespace zen
{
	namespace
	{
		// @thirdparty Begin - tessera
		// ASCII の連続を 8 バイトずつ飛ばす(各マルチバイト文字の後にも飛ばし直す)手順は、
		// tessera(https://github.com/emrahsungu/tessera、commit 42ac6395)の cpp/include/tessera/tessera_reader.hpp
		// Verifier::valid_utf8 を基にした(Zen の型・命名に合わせて書き直した。判定規則は Zen の旧 FieldTaggedReader と同じ)。
		// Copyright (c) Tessera contributors.
		// Licensed under the Apache License, Version 2.0 — 全文: 同じフォルダの tessera.LICENSE.txt(記録は tessera.tps)。
		// 変更点(Apache-2.0 §4(b)): 関数へ切り出し・memcpy で 8 バイトを読む・判定ループを Zen の規則のまま残した。
		size_t SkipAscii(const uint8_t* bytes, size_t index, size_t size) noexcept
		{
			while (size - index >= 8)
			{
				uint64_t word{};
				std::memcpy(&word, bytes + index, sizeof(word));
				if ((word & 0x8080808080808080ull) != 0)
				{
					break;
				}
				index += 8;
			}
			return index;
		}
		// @thirdparty End - tessera
	}

	bool IsValidUtf8(const std::byte* data, size_t size) noexcept
	{
		const auto* bytes{ reinterpret_cast<const uint8_t*>(data) };
		size_t i{ SkipAscii(bytes, 0, size) };
		while (i < size)
		{
			const uint8_t b0{ bytes[i] };
			if (b0 < 0x80u)
			{
				++i;
				continue;
			}
			size_t length{};
			uint32_t code{};
			if ((b0 & 0xE0u) == 0xC0u) { length = 2; code = b0 & 0x1Fu; }
			else if ((b0 & 0xF0u) == 0xE0u) { length = 3; code = b0 & 0x0Fu; }
			else if ((b0 & 0xF8u) == 0xF0u) { length = 4; code = b0 & 0x07u; }
			else { return false; }
			if (size - i < length)
			{
				return false;
			}
			for (size_t k{ 1 }; k < length; ++k)
			{
				const uint8_t bk{ bytes[i + k] };
				if ((bk & 0xC0u) != 0x80u)
				{
					return false;
				}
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
			i = SkipAscii(bytes, i + length, size);
		}
		return true;
	}
}
