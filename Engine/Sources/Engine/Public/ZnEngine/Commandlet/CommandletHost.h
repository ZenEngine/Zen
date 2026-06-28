#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Strings/String.h> // StringView

namespace zen
{
	class CommandLine;

	/**
	* `--run=<Name>` のコマンドレットを reflection で名前解決し、構築 → Run → 破棄するディスパッチャ。
	* Entry はこのホストを呼ぶだけで、個々のコマンドを一切知らない(UCommandlet のディスパッチ相当)。
	* 発見できるのは登録子が走った型だけなので、コマンドを持つモジュールがロード済みであること。
	*/
	class ZNENGINE_API CommandletHost final
	{
	public:
		// Run が返す特殊 exit code(コマンドレット本体の戻り値と衝突しうる点は許容: 診断はログにも出す)。
		static constexpr int kNotFound = 2;
		static constexpr int kNotConstructible = 3;

		/**
		* name に一致するコマンドレットを実行し exit code を返す。
		* name は型名そのもの、または "Commandlet" サフィックスを省いた名前で一致する(UE 流)。
		* name が "help" / "list" の場合は登録済みコマンドレットを列挙して 0 を返す。
		*/
		[[nodiscard]] static int Run(StringView name, const CommandLine& args);

		/** 登録済み(具象)コマンドレットをログに列挙する。 */
		static void List();
	};
}
