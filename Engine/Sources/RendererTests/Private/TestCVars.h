#pragma once

#include <ZnCore/Console/Console.h>
#include <ZnCore/Strings/String.h>

#include <vector>

namespace zen::test
{
	/**
	* テスト中だけ CVar を変える(スコープを抜けると変更前の状態 = 値と設定の優先度へ戻す)。CVar はプロセス全体のグローバルなので、
	* 戻さないと同じプロセスで後に走るテストの描画経路が変わる。
	*/
	class ScopedCVars final
	{
	public:
		ScopedCVars() = default;
		ScopedCVars(const ScopedCVars&) = delete;
		ScopedCVars& operator=(const ScopedCVars&) = delete;

		~ScopedCVars()
		{
			for (auto it = _saved.rbegin(); it != _saved.rend(); ++it)
			{
				if (ICVar* cvar{ ConsoleRegistry::Get().FindCVar(StringView{ it->name }) })
				{
					(void)cvar->RestoreState(it->state);
				}
			}
		}

		/** name を value にする(初回だけ変更前の値を控える)。存在しない CVar は false。 */
		bool Set(const char8_t* name, const char8_t* value)
		{
			ICVar* cvar{ ConsoleRegistry::Get().FindCVar(StringView{ name }) };
			if (cvar == nullptr)
			{
				return false;
			}
			bool saved{ false };
			for (const Saved& entry : _saved)
			{
				saved = saved || entry.name == String{ name };
			}
			if (!saved)
			{
				_saved.push_back(Saved{ String{ name }, cvar->CaptureState() });
			}
			return cvar->SetFromString(StringView{ value }, CVarSetBy::Console);
		}

	private:
		struct Saved final
		{
			String name;
			CVarState state;
		};
		std::vector<Saved> _saved{};
	};
}
