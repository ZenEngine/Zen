#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Delegate/Delegate.h>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace zen
{
	/**
	* フレーム位相。EngineLoop が各アンカーで TickScheduler::Tick(group) を呼ぶ。値順=実行順。
	* 位相は「データアクセス契約」: その位相で何を読み書きしてよいかの規約であり、位相境界が
	* フレーム全体の同期点になる(将来 tick 内をジョブ化しても境界は join 点として不変)。
	*/
	enum class TickGroup : uint8_t
	{
		/**
		* 外部入力の取り込み(エディタ・ネットワーク等)。World を書く最初の位相。
		* デバイス BeginFrame 後・アップロード Flush 前 = ここで積んだ GPU 転送は同フレームで届く。
		* 描画状態は読まない。
		*/
		FrameBegin,

		/** ゲーム/カメラの更新。World の読み書き本体。 */
		Update,

		/**
		* 描画発行の直前 = CPU 状態が今フレームの描画へ反映される最終点。
		* World は読み中心で、描画への入力(ピック要求・ギズモ追従等)を書く。
		*/
		PreRender,

		/** 描画発行の後。GPU readback の消費と World への書き戻し(次フレームへ持ち越す状態)。 */
		PostRender,

		Count
	};

	/** Tick 1回分のフレーム情報(引数は将来ここへ追加し、シグネチャの churn を避ける)。 */
	struct TickInfo final
	{
		float deltaSeconds{ 0.0f };
		uint64_t frameNumber{ 0 };
	};

	class TaskSystem;
	class TickScheduler;

	/**
	* 所有者がメンバとして埋め込む tick 登録エントリ。グループ・優先度・実行体・有効フラグを持ち、
	* TickScheduler::Register/Unregister で出し入れする。破棄時に登録が残っていれば自動解除(RAII)。
	*
	* 契約:
	* - 非コピー・非ムーブ(scheduler が本体アドレスを保持するため。所有者メンバとして固定アドレス前提)。
	* - callback 内での Unregister(自分自身を含む)は安全。**callback 内での本体破棄は禁止**(assert 検出。
	*   破棄したい場合は callback 内で Unregister だけ行い、破棄は return 後に行う)。
	* - callback 内で TaskSystem にジョブを撒くのは自由だが、return までに join すること
	*   (位相境界の同期保証を tick 側が壊さない)。
	*/
	class ZNENGINE_API TickFunction final
	{
	public:
		TickFunction() = default;
		~TickFunction(); // 登録が残っていれば自動解除。実行中 callback 内での破棄は assert(契約違反)

		TickFunction(const TickFunction&) = delete;
		TickFunction& operator=(const TickFunction&) = delete;
		TickFunction(TickFunction&&) = delete;
		TickFunction& operator=(TickFunction&&) = delete;

		/** 実行体を束縛する(登録前に呼ぶ)。シグネチャは void(const TickInfo&)。 */
		template<class Fn>
		void BindLambda(Fn&& fn)
		{
			_callback.BindLambda(std::forward<Fn>(fn));
		}

		/** 所属位相。登録後の変更は不可(assert)。 */
		void SetGroup(TickGroup group);

		/** グループ内の実行順(小さいほど先。既定 0。同値は登録順)。登録後の変更は不可(assert)。 */
		void SetPriority(int32_t priority);

		/** プロファイラゾーン名(静的リテラル前提。所有しない)。 */
		void SetDebugName(const char8_t* name) noexcept { _debugName = name; }

		/**
		* 並列実行を許可する(既定 false)。concurrent tick は位相先頭に fork され、sequential 実行の
		* **前に join** される(overlap なし: sequential は常に「安全な島」で、concurrent の結果が見える)。
		* concurrent 同士の相互順序は保証しない(順序が要るものは sequential のまま)。登録前のみ変更可。
		*/
		void SetConcurrent(bool concurrent);
		[[nodiscard]] bool IsConcurrent() const noexcept { return _concurrent; }

		/**
		* 実行の有効/無効(次の判定から効く)。ゲームスレッドから呼ぶこと(worker からは assert+no-op。
		* 登録前はどのスレッドでも可)。
		*/
		void SetEnabled(bool enabled) noexcept;
		[[nodiscard]] bool IsEnabled() const noexcept { return _enabled; }

		[[nodiscard]] bool IsRegistered() const noexcept { return _scheduler != nullptr; }
		[[nodiscard]] TickGroup Group() const noexcept { return _group; }
		[[nodiscard]] int32_t Priority() const noexcept { return _priority; }

	private:
		friend class TickScheduler;

		TDelegate<void(const TickInfo&)> _callback{};
		TickScheduler* _scheduler{ nullptr };  // 登録先(未登録は null。RAII 解除と二重登録検出に使う)
		uint64_t _registrationOrder{ 0 };      // Register 時に採番(ソートキーの第2キー)
		TickGroup _group{ TickGroup::Update };
		int32_t _priority{ 0 };
		const char8_t* _debugName{ u8"Tick" };
		bool _enabled{ true };
		bool _concurrent{ false };
	};

	/**
	* TickFunction 登録式のフレーム位相スケジューラ。EngineLoop が所有し、フレーム内の各アンカーで
	* Tick(group) を呼ぶ。グループ内は {priority, 登録順} の昇順で逐次実行する(決定的)。
	*
	* 並列実行(SetConcurrent): TaskSystem が設定されていれば、concurrent 指定の tick を位相先頭で
	* worker へ fork し、sequential 実行の前に join する(overlap なし)。TaskSystem 未設定なら全 tick を
	* 逐次実行(フォールバック)。Register/Unregister/SetEnabled/Tick は**ゲームスレッド専用**
	* (violation は assert + no-op で全構成において状態を壊さない)。
	*
	* 再入セマンティクス(ゲームスレッド専用):
	* - ディスパッチ中の Unregister は即時安全: 返った時点で「同フレーム内も含めて以後呼ばれない」を保証
	*   (スロットを即 null 化し、イテレーションは各ステップでスロットを再読みする)。
	* - ディスパッチ中の Register は pending に積み、**その Tick(group) 呼び出しの終了時に有効化**する。
	*   実行中グループの同フレーム実行はされないが、同フレームの後続グループでは実行される。
	*   ディスパッチ外の Register は即時有効。
	* - callback 内から Tick() の再入は禁止(assert)。
	*/
	class ZNENGINE_API TickScheduler final
	{
	public:
		TickScheduler() = default;
		~TickScheduler();

		TickScheduler(const TickScheduler&) = delete;
		TickScheduler& operator=(const TickScheduler&) = delete;
		TickScheduler(TickScheduler&&) = delete;
		TickScheduler& operator=(TickScheduler&&) = delete;

		/** 登録する。fn は callback 束縛済みであること。二重登録は assert。 */
		void Register(TickFunction& fn);

		/** 解除する。ディスパッチ中でも安全(返った時点で以後呼ばれない)。未登録なら何もしない。 */
		void Unregister(TickFunction& fn);

		/** グループを実行する(EngineLoop のアンカーが呼ぶ)。callback 内からの再入は assert。 */
		void Tick(TickGroup group, const TickInfo& info);

		/** ディスパッチ中の現在位相(外は Count)。位相アクセス契約のデバッグ検証の土台。 */
		[[nodiscard]] TickGroup CurrentGroup() const noexcept { return _currentGroup; }

		/** 並列実行の供給元(非所有)。null なら concurrent 指定の tick も逐次実行(フォールバック)。 */
		void SetTaskSystem(TaskSystem* taskSystem) noexcept { _taskSystem = taskSystem; }

	private:
		friend class TickFunction; // デストラクタが「実行中の破棄」検出のため _executing を照合する

		struct Group final
		{
			// {priority, registrationOrder} 昇順のスロット列。ディスパッチ中の Unregister は
			// スロットを null 化するだけ(除去・圧縮はディスパッチ終了時)。
			std::vector<TickFunction*> slots{};
		};

		void Insert(TickFunction& fn);

		[[nodiscard]] bool IsOwnerThread() const noexcept { return std::this_thread::get_id() == _ownerThread; }

		// 登録・解除・有効/無効の変更をしてよいか = 生成スレッドで、かつ並列 tick の区間(fork〜join)の外。
		// 並列 tick は worker のほか、join で待つゲームスレッドが引き取って実行することもある(TaskHandle::Wait)。
		// スレッドの同一性だけでは「並列 tick の中から呼んだ」を見分けられないので、区間の印でも見る。
		[[nodiscard]] bool IsMutationAllowed() const noexcept
		{
			return IsOwnerThread() && !_concurrentPhase.load(std::memory_order::acquire);
		}

		Group _groups[static_cast<size_t>(TickGroup::Count)]{};
		TaskSystem* _taskSystem{ nullptr };                          // 並列 tick の供給元(非所有)
		std::thread::id _ownerThread{ std::this_thread::get_id() }; // 変更 API を許すスレッド(=生成スレッド)
		std::vector<TickFunction*> _pendingRegister{};   // ディスパッチ中に Register されたもの
		uint64_t _nextRegistrationOrder{ 1 };            // 0 は未採番の意味に予約
		TickFunction* _executing{ nullptr };             // 実行中エントリ(callback 内破棄の検出用)
		TickGroup _currentGroup{ TickGroup::Count };     // ディスパッチ中のグループ(外は Count)
		bool _dispatching{ false };
		std::atomic<bool> _concurrentPhase{ false };     // 並列 tick の区間(fork〜join)の中。並列 tick の側から読むので atomic
	};
}
