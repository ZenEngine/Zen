#include <ZnRenderCore/PassConstantsCapture.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/String.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPassConstants, Info, All);

		// 1 回だけの操作なので CVar ではなくコマンド(描画側が CVar を書き戻さない)。
		std::atomic<bool> GDumpPassConstantsRequested{ false };
		ConsoleCommand GCmdDumpPassConstants{
			u8"r.Debug.DumpPassConstants",
			u8"切り分け用: 次の描画フレームの全パスの定数(b2)と view 定数(b1)をログへ出す(1 回だけ)。MeshletCookQuality.md §79.3",
			[](Span<const StringView>)
			{
				GDumpPassConstantsRequested.store(true, std::memory_order::relaxed);
			}
		};

		struct CapturedConstants final
		{
			String pass{};
			const char8_t* kind{ nullptr };
			uint64_t sequence{ 0 };
			std::vector<uint8_t> bytes{};
		};

		std::atomic<bool> GActive{ false };
		std::atomic<uint64_t> GSequence{ 0 };
		std::mutex GMutex{};
		std::vector<CapturedConstants> GEntries{};
		thread_local const char8_t* GCurrentPass{ nullptr };

		uint64_t HashBytes(const std::vector<uint8_t>& bytes) noexcept
		{
			uint64_t hash{ 0xcbf29ce484222325ull }; // FNV-1a 64
			for (const uint8_t b : bytes)
			{
				hash = (hash ^ b) * 0x100000001b3ull;
			}
			return hash;
		}
	}

	bool PassConstantsCapture::IsActive() noexcept
	{
		return GActive.load(std::memory_order::relaxed);
	}

	void PassConstantsCapture::Record(const char8_t* kind, const void* data, const uint64_t sizeInBytes)
	{
		if (!IsActive())
		{
			return;
		}
		CapturedConstants entry{};
		entry.pass = String{ GCurrentPass != nullptr ? GCurrentPass : u8"<no pass>" };
		entry.kind = kind;
		entry.sequence = GSequence.fetch_add(1, std::memory_order::relaxed);
		entry.bytes.resize(static_cast<size_t>(sizeInBytes));
		std::memcpy(entry.bytes.data(), data, static_cast<size_t>(sizeInBytes));
		const std::lock_guard lock{ GMutex };
		GEntries.push_back(std::move(entry));
	}

	void PassConstantsCapture::SetCurrentPass(const char8_t* passName) noexcept
	{
		GCurrentPass = passName;
	}

	void PassConstantsCapture::BeginFrame()
	{
		if (!GDumpPassConstantsRequested.exchange(false, std::memory_order::relaxed))
		{
			return;
		}
		{
			const std::lock_guard lock{ GMutex };
			GEntries.clear();
		}
		GSequence.store(0, std::memory_order::relaxed);
		GActive.store(true, std::memory_order::relaxed);
	}

	void PassConstantsCapture::EndFrame()
	{
		if (!GActive.exchange(false, std::memory_order::relaxed))
		{
			return;
		}
		std::vector<CapturedConstants> entries{};
		{
			const std::lock_guard lock{ GMutex };
			entries.swap(GEntries);
		}
		// 並列記録ではパスの記録の順がスレッドで入れ替わる = パス名で並べる(同じパス名の中は記録の順)。
		std::stable_sort(entries.begin(), entries.end(), [](const CapturedConstants& a, const CapturedConstants& b)
			{
				const int32_t c{ static_cast<int32_t>(a.pass.Compare(b.pass.ToView())) };
				return c != 0 ? c < 0 : a.sequence < b.sequence;
			});
		ZEN_LOG(LogPassConstants, Info, u8"[PassConstants] begin {Count}", static_cast<uint64_t>(entries.size()));
		static constexpr char8_t kHex[]{ u8"0123456789abcdef" };
		for (const CapturedConstants& entry : entries)
		{
			String hex{};
			hex.Reserve(entry.bytes.size() * 2);
			for (const uint8_t b : entry.bytes)
			{
				hex.PushBack(kHex[b >> 4]);
				hex.PushBack(kHex[b & 15]);
			}
			ZEN_LOG(LogPassConstants, Info, u8"[PassConstants] {Pass} | {Kind} | {Size} | {Hash} | {Hex}",
				entry.pass.ToView(), entry.kind, static_cast<uint64_t>(entry.bytes.size()), HashBytes(entry.bytes), hex.ToView());
		}
		ZEN_LOG(LogPassConstants, Info, u8"[PassConstants] end");
	}
}
