#include <ZnCore/Misc/Unattended.h>
#include <ZnCore/Hal/PlatformMisc.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <mutex>

namespace zen
{
	namespace
	{
		// 登録はバイナリのロード時(ローダーロック下・メモリ系の初期化前もあり得る)に来るので、
		// ヒープを使わない固定長。バイナリ数は数十なので十分な余裕を取る。
		constexpr size_t MaxBinaryHooks{ 256 };

		struct UnattendedState final
		{
			std::mutex mutex{};
			std::array<UnattendedBinaryHook, MaxBinaryHooks> hooks{};
			size_t hookCount{ 0 };
			bool enabled{ false };
		};

		// 静的初期化順に依存しないよう関数ローカル static(登録は他 TU / 他バイナリの静的初期化から来る)。
		[[nodiscard]] UnattendedState& State() noexcept
		{
			static UnattendedState state{};
			return state;
		}

		std::atomic<bool> GUnattended{ false };
	}

	void EnableUnattendedMode() noexcept
	{
		UnattendedState& state{ State() };
		const std::scoped_lock lock{ state.mutex };
		if (state.enabled)
		{
			return;
		}
		state.enabled = true;
		GUnattended.store(true, std::memory_order_release);

		PlatformMisc::SuppressErrorDialogs();
		// デバッガ接続時は未処理例外でデバッガに止まってほしい(人が見ている)ので入れない。
		if (!PlatformMisc::IsDebuggerPresent())
		{
			PlatformMisc::InstallCrashHandler();
		}
		detail::ConfigureBinaryCrtForUnattended(); // Core 自身の CRT(登録の有無に依らず確実に)
		for (size_t index{ 0 }; index < state.hookCount; ++index)
		{
			state.hooks[index]();
		}
	}

	bool IsUnattended() noexcept
	{
		return GUnattended.load(std::memory_order_acquire);
	}

	UnattendedBinaryRegistration::UnattendedBinaryRegistration(const UnattendedBinaryHook hook) noexcept
	{
		if (hook == nullptr)
		{
			return;
		}
		UnattendedState& state{ State() };
		const std::scoped_lock lock{ state.mutex };
		if (state.hookCount < MaxBinaryHooks)
		{
			state.hooks[state.hookCount++] = hook;
			_hook = hook;
		}
		if (state.enabled)
		{
			hook(); // 有効化後にロードされたバイナリ(プラグイン DLL 等)
		}
	}

	UnattendedBinaryRegistration::~UnattendedBinaryRegistration()
	{
		if (_hook == nullptr)
		{
			return;
		}
		// アンロードされるバイナリの関数ポインタを残さない。
		UnattendedState& state{ State() };
		const std::scoped_lock lock{ state.mutex };
		for (size_t index{ 0 }; index < state.hookCount; ++index)
		{
			if (state.hooks[index] == _hook)
			{
				state.hooks[index] = state.hooks[--state.hookCount];
				break;
			}
		}
	}
}
