#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Misc/EnumBitFlags.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <atomic>
#include <cstdint>
#include <ZnCore/Containers/Span.h>
#include <utility>
#include <vector>

/**
* コンソール変数(CVar)とコンソールコマンド。
*
* 設計(UE+O3DEのハイブリッド):
* - 変数モデル: 型付き値 + フラグ + SetBy優先順位(簡素版) + 変更コールバック。
*   ただしレンダースレッド値二重化・フルSetByチェーン・スケーラビリティ統合は持たない。
* - コマンドは登録時にラムダを束ねる単純形(将来、関数リフレクションで型付き引数版を追加できる)。
*
* 宣言は静的オブジェクトの自己登録(ctorでConsoleRegistryへ登録):
*   static zen::CVarFloat CVarShadowBias("r.shadowBias", 0.5f, "Shadow depth bias");
*   ...
*   const float bias = CVarShadowBias.Get();
*
* static変数がリンカに削除されないよう、Zen-*ライブラリはwhole-archiveでリンクすること
* (sharpmakeで設定済み)。これはTypeRegistryの登録漏れ対策と同じ仕組み。
*
* スレッド: 数値CVarの読み取りはロックフリー(relaxed atomic)。設定・登録・コマンド実行は
* ゲームスレッド前提([[rhi-threading-model]])。防御的mutexは置かない。
*/
namespace zen
{
	enum class CVarFlags : uint32_t
	{
		None = 0,
		Cheat = 1 << 0,    /// チート扱い(出荷では無効化する想定)。
		ReadOnly = 1 << 1, /// コンソールからの変更不可(起動時設定のみ)。
		Hidden = 1 << 2,   /// コンソールUIの一覧に出さない。
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(CVarFlags)

	/** 値を「誰が設定したか」。数値が大きいほど優先。低優先は高優先を上書きできない。 */
	enum class CVarSetBy : uint8_t
	{
		Constructor = 0,
		Config,
		/** ユーザー設定(Settings.toml。Docs/Design/UserSettings.md §5)。プロジェクトの Config より強く、コマンドライン・コンソールより弱い。 */
		UserSettings,
		CommandLine,
		Console,
	};

	enum class CVarType : uint8_t
	{
		Int,
		Float,
		Bool,
		String,
	};

	/** CVar の状態(値 + 設定の優先度)。ICVar::CaptureState / RestoreState で一時的な変更を元へ戻すため。 */
	struct CVarState final
	{
		String value{};
		CVarSetBy setBy{ CVarSetBy::Constructor };
	};

	/** CVarの型消去インターフェース(コンソールUI・名前経由set/get用)。 */
	class ZNCORE_API ICVar
	{
	public:
		/**
		* デストラクタで登録簿から自分を外す(登録はコンストラクタ)= オブジェクトの寿命と登録が一致する。
		* プラグイン DLL が静的初期化の後にアンロードされても登録簿にぶら下がりポインタが残らない。
		*/
		virtual ~ICVar();

		ICVar(const ICVar&) = delete;
		ICVar& operator=(const ICVar&) = delete;

		[[nodiscard]] const char8_t* GetName() const noexcept { return _name; }
		[[nodiscard]] const char8_t* GetHelp() const noexcept { return _help; }
		[[nodiscard]] CVarFlags GetFlags() const noexcept { return _flags; }
		[[nodiscard]] CVarType GetType() const noexcept { return _type; }
		[[nodiscard]] CVarSetBy GetSetBy() const noexcept { return _setBy; }

		[[nodiscard]] bool IsHidden() const noexcept { return EnumContainsFlags(_flags, CVarFlags::Hidden); }
		[[nodiscard]] bool IsReadOnly() const noexcept { return EnumContainsFlags(_flags, CVarFlags::ReadOnly); }

		/** 現在値を文字列で返す(UI表示用)。 */
		[[nodiscard]] virtual String GetValueString() const = 0;

		/** 文字列から設定する。優先度が現在のSetBy未満なら無視してfalse。ReadOnlyはConsole経由で拒否。 */
		virtual bool SetFromString(StringView value, CVarSetBy setBy) = 0;

		/** 現在の状態(値 + 優先度)。 */
		[[nodiscard]] CVarState CaptureState() const { return CVarState{ GetValueString(), _setBy }; }

		/**
		* CaptureState で控えた状態へ戻す。値だけでなく**優先度も戻す**(Console で一時的に変えた後に戻しても、元が Constructor なら
		* 以後の Config / UserSettings の設定が再び効く)。テストなどの一時的な変更の後始末用。値を解釈できない・ReadOnly は false。
		*/
		bool RestoreState(const CVarState& state);

	protected:
		ICVar(const char8_t* name, const char8_t* help, CVarFlags flags, CVarType type);

		const char8_t* _name;
		const char8_t* _help;
		CVarFlags _flags;
		CVarType _type;
		CVarSetBy _setBy{ CVarSetBy::Constructor };
	};

	/** 数値/真偽のCVar。読み取りはロックフリー。 */
	template<typename T>
	class TCVar final : public ICVar
	{
	public:
		// 保持するコールバックはInplaceFunctionでインライン格納(ヒープ確保なし)。
		using ChangedCallback = InplaceFunction<void(const TCVar<T>&)>;

		TCVar(const char8_t* name, T defaultValue, const char8_t* help, CVarFlags flags = CVarFlags::None)
			: ICVar(name, help, flags, DeduceType())
			, _value{ defaultValue }
		{
		}

		[[nodiscard]] T Get() const noexcept { return _value.load(std::memory_order::relaxed); }

		void Set(T value, CVarSetBy setBy = CVarSetBy::Console)
		{
			if (static_cast<uint8_t>(setBy) < static_cast<uint8_t>(_setBy))
			{
				return; // 低優先は上書きしない。
			}
			_setBy = setBy;
			_value.store(value, std::memory_order::relaxed);
			if (_onChanged)
			{
				_onChanged(*this);
			}
		}

		void SetOnChanged(ChangedCallback callback) { _onChanged = std::move(callback); }

		[[nodiscard]] String GetValueString() const override;
		bool SetFromString(StringView value, CVarSetBy setBy) override;

	private:
		[[nodiscard]] static constexpr CVarType DeduceType()
		{
			if constexpr (std::is_same_v<T, bool>) { return CVarType::Bool; }
			else if constexpr (std::is_same_v<T, float>) { return CVarType::Float; }
			else { return CVarType::Int; }
		}

		std::atomic<T> _value;
		ChangedCallback _onChanged{};
	};

	using CVarInt = TCVar<int32_t>;
	using CVarFloat = TCVar<float>;
	using CVarBool = TCVar<bool>;
	// DLL境界用: 明示的インスタンス化(実体は Console.cpp)を import 側へ知らせる。
	extern template class ZNCORE_API TCVar<int32_t>;
	extern template class ZNCORE_API TCVar<float>;
	extern template class ZNCORE_API TCVar<bool>;

	/** 文字列CVar(ゲームスレッド前提、atomicにしない)。 */
	class ZNCORE_API CVarString final : public ICVar
	{
	public:
		/** 値が受け付けられたとき(優先度で拒否されなかったとき)に呼ぶ。TCVar の SetOnChanged と同じ契約。 */
		using ChangedCallback = InplaceFunction<void(const CVarString&)>;
		/** 値の検証(偽 = 拒否: 値も設定元も変えない = 優先度で拒否されたのと同じ扱い)。 */
		using Validator = InplaceFunction<bool(StringView)>;

		CVarString(const char8_t* name, StringView defaultValue, const char8_t* help, CVarFlags flags = CVarFlags::None)
			: ICVar(name, help, flags, CVarType::String)
			, _value{ defaultValue }
		{
		}

		[[nodiscard]] const String& Get() const noexcept { return _value; }

		void SetOnChanged(ChangedCallback callback) { _onChanged = std::move(callback); }

		/** 受け付ける値の形を絞る(形式違いの値で設定元だけが強くなるのを防ぐ。例: r.SetRes は "WxH" か空)。 */
		void SetValidator(Validator validator) { _validator = std::move(validator); }

		[[nodiscard]] String GetValueString() const override { return _value; }
		bool SetFromString(StringView value, CVarSetBy setBy) override;

	private:
		String _value;
		ChangedCallback _onChanged{};
		Validator _validator{};
	};

	/** コンソールコマンド。引数は空白区切りの文字列スライス。 */
	class ZNCORE_API ConsoleCommand final
	{
	public:
		// 保持するコールバックはInplaceFunctionでインライン格納(ヒープ確保なし)。
		using Callback = InplaceFunction<void(zen::Span<const StringView> args)>;

		ConsoleCommand(const char8_t* name, const char8_t* help, Callback callback);
		/** 登録簿から自分を外す(ICVar と同じ寿命規約)。 */
		~ConsoleCommand();

		ConsoleCommand(const ConsoleCommand&) = delete;
		ConsoleCommand& operator=(const ConsoleCommand&) = delete;

		[[nodiscard]] const char8_t* GetName() const noexcept { return _name; }
		[[nodiscard]] const char8_t* GetHelp() const noexcept { return _help; }
		void Execute(zen::Span<const StringView> args) const { _callback(args); }

	private:
		const char8_t* _name;
		const char8_t* _help;
		Callback _callback;
	};

	/** CVarとコマンドの中央レジストリ。ゲームスレッド前提。 */
	class ZNCORE_API ConsoleRegistry final
	{
	public:
		static ConsoleRegistry& Get();

		void RegisterCVar(ICVar* cvar);
		void RegisterCommand(ConsoleCommand* command);
		/** 登録解除(ICVar/ConsoleCommand のデストラクタから呼ばれる。未登録は無視)。 */
		void UnregisterCVar(ICVar* cvar);
		void UnregisterCommand(ConsoleCommand* command);

		[[nodiscard]] size_t CVarCount() const noexcept { return _cvars.size(); }
		[[nodiscard]] size_t CommandCount() const noexcept { return _commands.size(); }

		[[nodiscard]] ICVar* FindCVar(StringView name) const;
		[[nodiscard]] ConsoleCommand* FindCommand(StringView name) const;

		/**
		* コンソール入力1行を実行する。
		* "name"        → CVarなら現在値を、コマンドなら引数なし実行。
		* "name value"  → CVarに値を設定(setBy=Console)。
		* "name a b ..."→ コマンドに引数を渡して実行。
		* 結果(表示用メッセージ)を返す。
		*/
		String Execute(StringView commandLine, CVarSetBy setBy = CVarSetBy::Console);

		/** Execute の結果に成否を付けたもの。失敗 = 不明な名前・CVar に設定できない(型不一致/ReadOnly/低優先)。 */
		struct ExecuteResult final
		{
			String message{};
			bool succeeded{ false };
		};
		/** Execute と同じ。自動化(--cvars / --exec-at)が失敗を検出するために成否も返す(空行は成功扱い)。 */
		ExecuteResult ExecuteWithStatus(StringView commandLine, CVarSetBy setBy = CVarSetBy::Console);

		// その場で呼んで捨てる反復コールバックはテンプレートで受ける(所有もアロケーションもなし)。
		template<class Fn>
		void ForEachCVar(Fn&& fn) const
		{
			for (ICVar* cvar : _cvars)
			{
				fn(*cvar);
			}
		}

		template<class Fn>
		void ForEachCommand(Fn&& fn) const
		{
			for (ConsoleCommand* command : _commands)
			{
				fn(*command);
			}
		}

		/**
		* 予測変換: prefixに前方一致するCVar/コマンド名を集めて返す(大文字小文字無視、Hidden除外)。
		* maxResultsで打ち切る。名前はソート済み。
		*/
		[[nodiscard]] std::vector<String> GetCompletions(StringView prefix, size_t maxResults = 16) const;

	private:
		ConsoleRegistry() = default;
		std::vector<ICVar*> _cvars{};
		std::vector<ConsoleCommand*> _commands{};
	};
}
