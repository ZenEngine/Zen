#pragma once

#include <ZnCore/CoreApi.h>

#if defined(_WIN32)
#include <crtdbg.h>
#include <stdlib.h>
#endif

namespace zen
{
	/**
	 * 無人実行モード(テスト・CI・自動開発ループ)。画面の前に人がいない前提で、モーダルな窓
	 * (CRT の abort()/_ASSERT 窓、WER のクラッシュ窓、DLL 不在などのハードエラー窓、MessageBox)を出さず、
	 * stderr へ書いて失敗として終わらせる。プロセス単位で、一度有効にしたら戻さない。
	 *
	 * - テスト exe は main 冒頭で必ず有効化する。
	 * - Zen-Entry は --unattended で有効化する。
	 * - デバッガ接続時の assert → Break は変えない(人が見ているため)。
	 */
	ZNCORE_API void EnableUnattendedMode() noexcept;
	[[nodiscard]] ZNCORE_API bool IsUnattended() noexcept;

	/**
	 * _set_abort_behavior や _CrtSetReportMode は呼んだバイナリの CRT にしか効かない。エンジンは CRT を DLL(/MD, /MDd)で
	 * 共有するが、静的 CRT(/MT)を持つバイナリが混ざっても漏れないよう、各バイナリは自分の CRT を設定する関数を登録し、
	 * EnableUnattendedMode がそれを全部呼ぶ(有効化後にロードされたバイナリは登録時に即呼ばれる)。
	 * 登録は ZEN_IMPLEMENT_MODULE / ZEN_IMPLEMENT_APPLICATION が最終バイナリに 1 回行う(手書きしない)。
	 */
	using UnattendedBinaryHook = void (*)() noexcept;

	class ZNCORE_API UnattendedBinaryRegistration final
	{
	public:
		explicit UnattendedBinaryRegistration(UnattendedBinaryHook hook) noexcept;
		~UnattendedBinaryRegistration();

		UnattendedBinaryRegistration(const UnattendedBinaryRegistration&) = delete;
		UnattendedBinaryRegistration& operator=(const UnattendedBinaryRegistration&) = delete;

	private:
		UnattendedBinaryHook _hook{ nullptr };
	};

	namespace detail
	{
		// inline かつ非 export なので、この関数の実体はインクルードしたバイナリごとに 1 つずつでき、
		// そのバイナリの CRT を設定する。
		inline void ConfigureBinaryCrtForUnattended() noexcept
		{
#if defined(_WIN32)
			// abort(): "abort() has been called" 窓と WER 報告をやめ、終了コード 3 で落ちるだけにする。
			_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#if defined(_DEBUG)
			// _ASSERT / _CrtDbgReport(STL デバッグ検査・invalid parameter 等)を窓でなく stderr とデバッガ出力へ。
			_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
			_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
			_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
			_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
#endif
		}
	}
}

// 最終バイナリ(EXE / DLL)に 1 回。ModuleManager.h の ZEN_IMPLEMENT_MODULE / ZEN_IMPLEMENT_APPLICATION が展開する。
#define ZEN_IMPLEMENT_BINARY_UNATTENDED_HOOK()                                                         \
	namespace zen_modules                                                                              \
	{                                                                                                  \
		static const ::zen::UnattendedBinaryRegistration g_zenUnattendedBinaryRegistration{              \
			&::zen::detail::ConfigureBinaryCrtForUnattended };                                            \
	}
