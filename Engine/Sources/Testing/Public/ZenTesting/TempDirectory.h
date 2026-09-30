#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#include <share.h>
#else
#include <unistd.h>
#endif

namespace zen::test
{
	/**
	 * テスト用の一時ディレクトリ。%TEMP%\<name>-<pid>-<連番>-<乱数> を新しく作り、破棄時に中身ごと消す。
	 *
	 * 固定名(temp\ZenFooTest や temp\zen-foo.json)を使い回さないためのもの。固定名は
	 * - 同じテストを並行に走らせる(別の構成・別セッションの Verify.ps1)と互いのファイルを上書き・削除する、
	 * - 直前の実行のファイルをウイルス対策・インデクサが開いていると remove_all が消し損ね、次の書き込みが失敗する、
	 * という間欠失敗の元になる。gtest の random_seed() はシャッフルしない限り 0 なので一意の材料にならない。
	 *
	 * 作れなければ例外(テストの失敗になる)。空のパスのまま進んで作業ディレクトリへ書くことはしない。
	 *
	 * 所有者ロック: ディレクトリ直下の `.owner` を生存中ずっと開いたまま持つ。破棄時に消し損ねた残骸(中のファイルを別の
	 * 何かが開いていた等)は `.owner` を置き直して残し、後の実行が「`.owner` を排他で開けた = 所有者は終了済み」のものだけ回収する。
	 * 時刻では判定しない(デバッガで止めた長時間の実行を消さない)。Windows 以外は削除拒否が無いので回収しない。
	 *
	 * death test(threadsafe)の子はテスト本体を別プロセスで再実行するので、子で作ったディレクトリは親とは別になる。
	 * 親子で共有したい場合は環境変数などで親のパスを渡す。
	 */
	class TempDirectory final
	{
	public:
		explicit TempDirectory(const std::string_view name)
		{
			static std::atomic<uint32_t> counter{ 0 };
			std::error_code error{};
			const std::filesystem::path root{ std::filesystem::temp_directory_path(error) };
			if (error || root.empty())
			{
				throw std::runtime_error{ "一時ディレクトリの場所を取れない: " + error.message() };
			}
			SweepAbandoned(root, name);
			for (uint32_t attempt{ 0 }; attempt < 16; ++attempt)
			{
				const std::filesystem::path candidate{ root / (std::string{ name } + "-" + std::to_string(ProcessId()) + "-" +
					std::to_string(counter.fetch_add(1, std::memory_order_relaxed)) + "-" + std::to_string(std::random_device{}())) };
				// create_directory は既にあれば false(= 他と衝突)。新しく作れたものだけを使う。
				if (std::filesystem::create_directory(candidate, error) && !error)
				{
					_path = candidate;
					_owner = OpenOwnerLock(candidate / OwnerLockName);
					if (_owner == nullptr)
					{
						std::filesystem::remove_all(candidate, error);
						_path.clear();
						throw std::runtime_error{ "一時ディレクトリの所有者ロックを作れない: " + candidate.string() };
					}
					return;
				}
			}
			throw std::runtime_error{ "一意な一時ディレクトリを作れない: " + std::string{ name } + " (" + error.message() + ")" };
		}

		~TempDirectory()
		{
			if (_owner != nullptr)
			{
				std::fclose(_owner);
			}
			if (!_path.empty())
			{
				RemoveOrLeaveForSweep(_path); // 消し損ねた分は後の実行が回収する
			}
		}

		TempDirectory(const TempDirectory&) = delete;
		TempDirectory& operator=(const TempDirectory&) = delete;

		[[nodiscard]] const std::filesystem::path& Path() const noexcept
		{
			return _path;
		}

		/** ディレクトリ直下のファイル(またはサブディレクトリ)のパス。 */
		[[nodiscard]] std::filesystem::path operator/(const std::filesystem::path& child) const
		{
			return _path / child;
		}

	private:
		static constexpr const char* OwnerLockName{ ".owner" };

		/** 生存中は削除を拒むファイル(Windows: 共有モードに削除を含めない)。 */
		[[nodiscard]] static std::FILE* OpenOwnerLock(const std::filesystem::path& path)
		{
#if defined(_WIN32)
			return ::_wfsopen(path.c_str(), L"wb", _SH_DENYNO);
#else
			return std::fopen(path.c_str(), "wb");
#endif
		}

		/**
		 * 消す。消し損ねたら(中のファイルを別の何かが開いている等)`.owner` を置き直して(誰も開かない)、後の掃除の対象に残す。
		 * remove_all は途中で失敗すると `.owner` だけ先に消えていることがあり、そのままでは二度と回収されない。
		 */
		static void RemoveOrLeaveForSweep(const std::filesystem::path& directory)
		{
			std::error_code error{};
			std::filesystem::remove_all(directory, error);
			if (error && std::filesystem::is_directory(directory, error))
			{
				if (std::FILE* const marker{ OpenOwnerLock(directory / OwnerLockName) })
				{
					std::fclose(marker);
				}
			}
		}

		/** 所有者が生きているか = `.owner` を誰かが開いたままか(排他で開けなければ生きている)。 */
		[[nodiscard]] static bool IsOwnerAlive([[maybe_unused]] const std::filesystem::path& owner)
		{
#if defined(_WIN32)
			std::FILE* const probe{ ::_wfsopen(owner.c_str(), L"ab", _SH_DENYRW) };
			if (probe == nullptr)
			{
				return true;
			}
			std::fclose(probe);
			return false;
#else
			return true;
#endif
		}

		/**
		 * 同じ名前の残骸のうち、所有者が終了したもの(`.owner` を排他で開けたもの)だけを消す。生きている所有者の `.owner` は
		 * 開いたままなので残る。`.owner` の無いもの(作成直後でまだ開いていない・旧形式)は触らない。
		 */
		static void SweepAbandoned([[maybe_unused]] const std::filesystem::path& root, [[maybe_unused]] const std::string_view name)
		{
#if defined(_WIN32)
			const std::string prefix{ std::string{ name } + "-" };
			std::error_code error{};
			for (std::filesystem::directory_iterator it{ root, error }, end{}; !error && it != end; it.increment(error))
			{
				const std::string entryName{ it->path().filename().string() };
				std::error_code entryError{};
				if (entryName.rfind(prefix, 0) != 0 || !it->is_directory(entryError) || entryError)
				{
					continue;
				}
				const std::filesystem::path owner{ it->path() / OwnerLockName };
				if (std::filesystem::is_regular_file(owner, entryError) && !entryError && !IsOwnerAlive(owner))
				{
					RemoveOrLeaveForSweep(it->path());
				}
			}
#endif
		}

		[[nodiscard]] static uint32_t ProcessId() noexcept
		{
#if defined(_WIN32)
			return static_cast<uint32_t>(::_getpid());
#else
			return static_cast<uint32_t>(::getpid());
#endif
		}

		std::filesystem::path _path{};
		std::FILE* _owner{ nullptr };
	};
}
