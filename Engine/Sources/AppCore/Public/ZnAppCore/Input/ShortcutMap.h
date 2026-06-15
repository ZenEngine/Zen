#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Strings/String.h>

#include <vector>

namespace zen
{
	/**
	* キーチョード → コンソール/コマンド行 のバインディング表(VS Code流: コマンドとバインドを分離)。
	*
	* - コマンド自体(ConsoleRegistryのコマンド/CVar)はチョードを持たない。どのキーで起動するかは
	*   この表が外側で決める。これにより config からの上書きや、エディタのキーバインド編集UIに繋げやすい。
	* - 値は「コマンド行」(例: u8"console.toggle" や u8"stat.fps 1")。一致時は呼び出し側が
	*   ConsoleRegistry::Execute(line) で実行する(本クラスは入力→idの解決のみ。実行や文脈判定は持たない)。
	* - @TODO(Phase2/3): when文脈、CanExecute/チェック状態、ラベル付きコマンドメタデータ(メニュー/ツールバー)。
	*/
	class ZNAPPCORE_API ShortcutMap final
	{
	public:
		void Bind(InputChord chord, StringView commandLine)
		{
			for (Binding& binding : _bindings)
			{
				if (binding.chord == chord)
				{
					binding.commandLine = String{ commandLine };
					return;
				}
			}
			_bindings.push_back(Binding{ chord, String{ commandLine } });
		}

		/** chordに対応するコマンド行を返す。無ければ空ビュー。 */
		[[nodiscard]] StringView Find(InputChord chord) const
		{
			for (const Binding& binding : _bindings)
			{
				if (binding.chord == chord)
				{
					return binding.commandLine;
				}
			}
			return StringView{};
		}

	private:
		struct Binding final
		{
			InputChord chord{};
			String commandLine{};
		};

		std::vector<Binding> _bindings{};
	};
}
