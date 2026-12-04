#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Tasks/TaskSystem.h>

#include <algorithm>
#include <string>

namespace zen
{
	TickFunction::~TickFunction()
	{
		if (_scheduler != nullptr)
		{
			// 実行中の callback の内側で自分を破棄するのは契約違反(TDelegate::Execute のスタック上で
			// callable ごと消える=未定義動作)。Unregister だけなら合法・破棄は return 後に行うこと。
			ZEN_ASSERT_MSG(_scheduler->_executing != this,
				u8"実行中の callback 内で TickFunction を破棄した(Unregister は可・破棄は return 後に)");
			_scheduler->Unregister(*this);
		}
	}

	void TickFunction::SetGroup(TickGroup group)
	{
		ZEN_ASSERT_MSG(_scheduler == nullptr, u8"登録中の TickFunction のグループは変更できない");
		ZEN_ASSERT(group < TickGroup::Count);
		if (_scheduler != nullptr || group >= TickGroup::Count)
		{
			return; // 契約違反時も状態を壊さない(assert ハンドラ Continue で継続しても安全)
		}
		_group = group;
	}

	void TickFunction::SetPriority(int32_t priority)
	{
		ZEN_ASSERT_MSG(_scheduler == nullptr, u8"登録中の TickFunction の優先度は変更できない");
		if (_scheduler != nullptr)
		{
			return; // 契約違反時も状態を壊さない
		}
		_priority = priority;
	}

	void TickFunction::SetConcurrent(bool concurrent)
	{
		ZEN_ASSERT_MSG(_scheduler == nullptr, u8"登録中の TickFunction の並列指定は変更できない");
		if (_scheduler != nullptr)
		{
			return; // 契約違反時も状態を壊さない
		}
		_concurrent = concurrent;
	}

	void TickFunction::SetEnabled(bool enabled) noexcept
	{
		// 登録中はゲームスレッド(スケジューラ生成スレッド)のみ、かつ並列 tick の区間の外。並列 tick の中から握られると
		// スロット走査中の一貫性が保証できないため、契約違反は no-op(assert で検出)。
		ZEN_ASSERT_MSG(_scheduler == nullptr || _scheduler->IsMutationAllowed(),
			u8"SetEnabled はゲームスレッドから、並列 tick の外で呼ぶこと");
		if (_scheduler != nullptr && !_scheduler->IsMutationAllowed())
		{
			return;
		}
		_enabled = enabled;
	}

	TickScheduler::~TickScheduler()
	{
		ZEN_ASSERT_MSG(!_dispatching, u8"ディスパッチ中に TickScheduler を破棄した");

		// 生き残り登録の back-pointer を断つ(TickFunction 側の RAII 解除が dangling を踏まないように)。
		for (Group& group : _groups)
		{
			for (TickFunction* fn : group.slots)
			{
				if (fn != nullptr)
				{
					fn->_scheduler = nullptr;
				}
			}
		}
		for (TickFunction* fn : _pendingRegister)
		{
			fn->_scheduler = nullptr;
		}
	}

	void TickScheduler::Register(TickFunction& fn)
	{
		ZEN_ASSERT_MSG(IsMutationAllowed(), u8"Register はゲームスレッドから、並列 tick の外で呼ぶこと");
		ZEN_ASSERT_MSG(fn._scheduler == nullptr, u8"TickFunction の二重登録");
		ZEN_ASSERT_MSG(fn._callback.IsBound(), u8"callback 未束縛の TickFunction は登録できない");
		if (!IsMutationAllowed() || fn._scheduler != nullptr || !fn._callback.IsBound())
		{
			return; // 契約違反時も状態を壊さない
		}

		fn._scheduler = this;
		fn._registrationOrder = _nextRegistrationOrder++;

		if (_dispatching)
		{
			// ディスパッチ中は pending に積み、この Tick(group) 呼び出しの終了時に有効化する
			// (実行中グループの同フレーム実行はしない。後続グループでは実行される)。
			_pendingRegister.push_back(&fn);
			return;
		}
		Insert(fn);
	}

	void TickScheduler::Unregister(TickFunction& fn)
	{
		if (fn._scheduler == nullptr)
		{
			return; // 未登録(冪等)
		}
		ZEN_ASSERT_MSG(IsMutationAllowed(), u8"Unregister はゲームスレッドから、並列 tick の外で呼ぶこと");
		ZEN_ASSERT_MSG(fn._scheduler == this, u8"別の TickScheduler に登録された TickFunction を解除しようとした");
		if (!IsMutationAllowed())
		{
			return; // 契約違反時も状態を壊さない(並列 tick の中からの解除はスロット走査と競合するため不可)
		}

		fn._scheduler = nullptr;

		// pending(まだリスト未挿入)にいるならそこから消す。
		if (const auto pendingIt{ std::find(_pendingRegister.begin(), _pendingRegister.end(), &fn) };
			pendingIt != _pendingRegister.end())
		{
			_pendingRegister.erase(pendingIt);
			return;
		}

		// スロットを即 null 化する(ディスパッチ中でも「返った時点で以後呼ばれない」を保証する要)。
		// 除去・圧縮はディスパッチ終了時(ディスパッチ外なら今)に行う。
		std::vector<TickFunction*>& slots{ _groups[static_cast<size_t>(fn._group)].slots };
		if (const auto it{ std::find(slots.begin(), slots.end(), &fn) }; it != slots.end())
		{
			*it = nullptr;
			if (!_dispatching)
			{
				slots.erase(it);
			}
		}
	}

	void TickScheduler::Tick(TickGroup group, const TickInfo& info)
	{
		ZEN_ASSERT_MSG(IsOwnerThread(), u8"Tick はゲームスレッドから呼ぶこと");
		ZEN_ASSERT_MSG(!_dispatching, u8"TickScheduler::Tick の再入(callback 内から Tick を呼んだ)");
		ZEN_ASSERT(group < TickGroup::Count);
		if (!IsOwnerThread() || _dispatching || group >= TickGroup::Count)
		{
			return; // 契約違反時も状態を壊さない(assert ハンドラ Continue で継続しても安全)
		}

		_dispatching = true;
		_currentGroup = group;

		std::vector<TickFunction*>& slots{ _groups[static_cast<size_t>(group)].slots };
		const bool parallel{ _taskSystem != nullptr };

		// ---- 1) concurrent tick を fork → join(overlap なし)。 ----
		// join までゲームスレッドは待機する=この間にユーザーコードは走らないので、スロット集合は
		// fork 時のスナップショットのまま不変(worker からの Register/Unregister は契約で禁止)。
		// sequential はこの後に実行される=concurrent の結果を安全に読める。
		if (parallel)
		{
			// 並列 tick は worker のほか、下の Wait で待つこのスレッドが引き取って実行することもある。
			// どちらで走っても、区間の中からの Register / Unregister / SetEnabled は契約違反(印で検出する)。
			_concurrentPhase.store(true, std::memory_order::release);
			TaskGroup taskGroup{ *_taskSystem };
			for (TickFunction* fn : slots)
			{
				if (fn == nullptr || !fn->_concurrent || !fn->_enabled)
				{
					continue;
				}
				taskGroup.Launch(TaskDesc{ .name = StringView{ fn->_debugName } },
					[fn, &info]
					{
						ZEN_PROFILE_ZONE_NAMED("TickFunction");
						ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(fn->_debugName),
							std::char_traits<char8_t>::length(fn->_debugName));
						fn->_callback.Execute(info);
					});
			}
			taskGroup.Wait();
			_concurrentPhase.store(false, std::memory_order::release);
		}

		// ---- 2) sequential tick を {priority, 登録順} で実行。 ----
		// インデックス走査(callback 内の Unregister は該当スロットを null 化するだけなので不変長)。
		// 各ステップでスロットを再読みし、null(=このフレームで解除済み)をスキップする。
		// TaskSystem 未設定時は concurrent 指定の tick もこの順序位置で実行する(フォールバック)。
		for (size_t i{ 0 }; i < slots.size(); ++i)
		{
			TickFunction* fn{ slots[i] };
			if (fn == nullptr || !fn->_enabled || (parallel && fn->_concurrent))
			{
				continue;
			}
			ZEN_PROFILE_ZONE_NAMED("TickFunction");
			ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(fn->_debugName),
				std::char_traits<char8_t>::length(fn->_debugName));
			_executing = fn;
			fn->_callback.Execute(info);
			_executing = nullptr;
		}

		_currentGroup = TickGroup::Count;
		_dispatching = false;

		// null スロットの圧縮(callback 内 Unregister の残骸)。
		slots.erase(std::remove(slots.begin(), slots.end(), nullptr), slots.end());

		// ディスパッチ中に Register されたものをここで有効化する(この Tick 呼び出しの終了時点)。
		if (!_pendingRegister.empty())
		{
			for (TickFunction* fn : _pendingRegister)
			{
				Insert(*fn);
			}
			_pendingRegister.clear();
		}
	}

	void TickScheduler::Insert(TickFunction& fn)
	{
		// {priority, registrationOrder} 昇順の位置へ挿入する(登録頻度は低くリストは短い前提の O(n))。
		std::vector<TickFunction*>& slots{ _groups[static_cast<size_t>(fn._group)].slots };
		const auto position{ std::find_if(slots.begin(), slots.end(),
			[&fn](const TickFunction* existing)
			{
				return existing != nullptr
					&& (existing->_priority > fn._priority
						|| (existing->_priority == fn._priority
							&& existing->_registrationOrder > fn._registrationOrder));
			}) };
		slots.insert(position, &fn);
	}
}
