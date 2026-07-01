#pragma once

#include "SceneSync/SceneSyncReplica.h"

#include <cstddef>
#include <cstdint>
#include <string>

// シーン同期 wire プロトコルのデコード(C# SceneSyncCodec と一致、全 little-endian)。
// payload = [byte type][stamp 25B: 16 guid + 8 seq + 1 origin][fields]。std のみ依存(エンジン非依存=単体検証可)。
namespace zen::scenesync
{
	// payload を little-endian で読む軽量カーソル(範囲外は ok=false)。
	struct Reader
	{
		const std::byte* p;
		const std::byte* end;
		bool ok{ true };

		uint8_t U8()
		{
			if (p >= end)
			{
				ok = false;
				return 0;
			}
			return static_cast<uint8_t>(*p++);
		}
		uint32_t U32()
		{
			uint32_t v{ 0 };
			for (int i{ 0 }; i < 4; ++i)
			{
				v |= static_cast<uint32_t>(U8()) << (8 * i);
			}
			return v;
		}
		int32_t I32() { return static_cast<int32_t>(U32()); }
		uint64_t U64()
		{
			uint64_t v{ 0 };
			for (int i{ 0 }; i < 8; ++i)
			{
				v |= static_cast<uint64_t>(U8()) << (8 * i);
			}
			return v;
		}
		void Skip(size_t n)
		{
			for (size_t i{ 0 }; i < n && ok; ++i)
			{
				(void)U8();
			}
		}
		std::string Str()
		{
			const int32_t n{ I32() };
			if (!ok || n <= 0)
			{
				return {};
			}
			std::string s;
			s.resize(static_cast<size_t>(n));
			for (int32_t i{ 0 }; i < n; ++i)
			{
				s[static_cast<size_t>(i)] = static_cast<char>(U8());
			}
			return s;
		}
	};

	// 1 メッセージ payload を適用先へ適用する。未知/破損は無視。
	// TTarget は BeginLoad/EndLoad/Spawn/Destroy/Rename/Reparent を持つ任意の型
	// (= SceneSyncReplica や ECS アダプタ)。コンパイル時多相(仮想なし)。
	template<typename TTarget>
	inline void ApplyMessage(const std::byte* data, size_t size, TTarget& replica)
	{
		Reader r{ data, data + size };
		const uint8_t type{ r.U8() };
		r.Skip(25); // stamp(SessionId/Seq/Origin)は replica では解釈しない

		switch (type)
		{
		case 1: // BeginLoad: AssetId(2×u64)
			(void)r.U64();
			(void)r.U64();
			replica.BeginLoad();
			break;
		case 2: // EndLoad
			replica.EndLoad();
			break;
		case 3: // Spawn: id, parent, index, name
		{
			const uint64_t id{ r.U64() };
			const uint64_t parent{ r.U64() };
			const int32_t index{ r.I32() };
			std::string name{ r.Str() };
			if (r.ok)
			{
				replica.Spawn(id, parent, index, std::move(name));
			}
			break;
		}
		case 4: // Destroy: id
		{
			const uint64_t id{ r.U64() };
			if (r.ok)
			{
				replica.Destroy(id);
			}
			break;
		}
		case 5: // Rename: id, name
		{
			const uint64_t id{ r.U64() };
			std::string name{ r.Str() };
			if (r.ok)
			{
				replica.Rename(id, std::move(name));
			}
			break;
		}
		case 6: // Reparent: id, parent, index
		{
			const uint64_t id{ r.U64() };
			const uint64_t parent{ r.U64() };
			const int32_t index{ r.I32() };
			if (r.ok)
			{
				replica.Reparent(id, parent, index);
			}
			break;
		}
		default:
			break;
		}
	}
}
