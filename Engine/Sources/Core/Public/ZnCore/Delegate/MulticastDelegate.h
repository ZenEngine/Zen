#pragma once

// 設計は O3DE(Open 3D Engine)の AZ::Event を参考にした移植です。
// AZStd 等の依存は持ち込まず、設計(RAII の Handler による自動 disconnect、broadcast 中の
// 接続/解除の遅延適用、Handler↔イベントの相互ポインタによる move 追従)のみをエンジン型へ移しています。
//
// Copyright (c) Contributors to the Open 3D Engine Project.
// For complete copyright and license terms please see the LICENSE at the root of this distribution.
// SPDX-License-Identifier: Apache-2.0 OR MIT

#include <ZnCore/Delegate/Delegate.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/AssertionMacros.h>

#include <type_traits>
#include <utility>

namespace zen
{
	template<typename Signature>
	class TMulticastDelegate;

	/**
	* マルチキャストデリゲート(複数の購読者へ通知する void シグネチャのイベント)。AZ::Event 相当。
	*
	* - 購読は **RAII の [[Handler]]**。Handler が生きている間だけ接続され、破棄で自動的に解除される
	*   (ぶら下がり購読を構造的に防ぐ)。`Connect` は Handler を返すので、呼び出し側がメンバ等で保持する。
	* - **再入安全**: `Broadcast` の最中に行われた接続/解除は、broadcast 完了後にまとめて反映する。
	* - Handler は move 可能(move すると相互ポインタを貼り替えるので接続は維持される)。
	* - イベント本体は非コピー・非ムーブ(購読者が本体への相互ポインタを持つため)。メンバとして置く想定。
	*/
	template<typename... Args>
	class TMulticastDelegate<void(Args...)>
	{
	public:
		using CallbackType = TDelegate<void(Args...)>;

		/** 1つの購読を表す RAII ハンドル。生存している間だけ接続される。 */
		class Handler
		{
		public:
			Handler() noexcept = default;

			/** callable(lambda 等)から構築する。Handler 自身は除外して move/copy を妨げない。 */
			template<typename F, typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, Handler>>>
			explicit Handler(F&& callback)
				: _callback{ CallbackType::CreateLambda(std::forward<F>(callback)) }
			{
			}

			~Handler() { Disconnect(); }

			Handler(const Handler&) = delete;
			Handler& operator=(const Handler&) = delete;

			Handler(Handler&& other) noexcept { MoveFrom(std::move(other)); }
			Handler& operator=(Handler&& other) noexcept
			{
				if (this != &other)
				{
					Disconnect();
					MoveFrom(std::move(other));
				}
				return *this;
			}

			[[nodiscard]] bool IsConnected() const noexcept { return _event != nullptr; }

			void Disconnect() noexcept
			{
				if (_event)
				{
					_event->Remove(this);
					_event = nullptr;
				}
			}

		private:
			friend class TMulticastDelegate;

			void MoveFrom(Handler&& other) noexcept
			{
				_callback = std::move(other._callback);
				_event = other._event;
				other._event = nullptr;
				// イベント側が保持する自分へのポインタを新しいアドレスへ貼り替える。
				if (_event)
				{
					_event->UpdateHandlerPointer(&other, this);
				}
			}

			TMulticastDelegate* _event{ nullptr };
			CallbackType _callback{};
		};

		TMulticastDelegate() noexcept = default;
		~TMulticastDelegate() { DisconnectAll(); }

		TMulticastDelegate(const TMulticastDelegate&) = delete;
		TMulticastDelegate& operator=(const TMulticastDelegate&) = delete;
		TMulticastDelegate(TMulticastDelegate&&) = delete;
		TMulticastDelegate& operator=(TMulticastDelegate&&) = delete;

		/** callable を接続し、その購読を表す Handler を返す(呼び出し側が保持すること)。 */
		template<typename F>
		[[nodiscard]] Handler Connect(F&& callback)
		{
			Handler handler{ std::forward<F>(callback) };
			Connect(handler);
			return handler;
		}

		/** 既存の Handler を接続する。 */
		void Connect(Handler& handler)
		{
			ZEN_ASSERT(!handler.IsConnected());
			handler._event = this;
			if (_broadcasting > 0)
			{
				_pendingConnections.Add(&handler);
			}
			else
			{
				_handlers.Add(&handler);
			}
		}

		/** 接続中の全 Handler を、シグネチャの引数で呼び出す。 */
		void Broadcast(Args... args)
		{
			++_broadcasting;
			// インデックス走査。Broadcast 中の解除はスロットを nullptr 化するだけにして、安全に飛ばす。
			for (Size i{ 0 }; i < _handlers.Num(); ++i)
			{
				Handler* const handler{ _handlers[i] };
				if (handler != nullptr && handler->_callback.IsBound())
				{
					handler->_callback.Execute(args...);
				}
			}
			--_broadcasting;
			if (_broadcasting == 0)
			{
				Flush();
			}
		}

		[[nodiscard]] bool HasConnections() const noexcept
		{
			return _handlers.Num() > 0 || _pendingConnections.Num() > 0;
		}

	private:
		friend class Handler;
		using Size = std::size_t;

		void Remove(Handler* handler) noexcept
		{
			if (_broadcasting > 0)
			{
				// 走査中はスロットを無効化するだけ(Flush で詰める)。
				NullOut(_handlers, handler);
				NullOut(_pendingConnections, handler);
			}
			else
			{
				SwapRemoveFirst(_handlers, handler);
				SwapRemoveFirst(_pendingConnections, handler);
			}
		}

		void UpdateHandlerPointer(Handler* from, Handler* to) noexcept
		{
			for (Size i{ 0 }; i < _handlers.Num(); ++i)
			{
				if (_handlers[i] == from) { _handlers[i] = to; return; }
			}
			for (Size i{ 0 }; i < _pendingConnections.Num(); ++i)
			{
				if (_pendingConnections[i] == from) { _pendingConnections[i] = to; return; }
			}
		}

		void Flush()
		{
			// 無効化されたスロットを詰める(順序維持の write-index 圧縮)。
			Size write{ 0 };
			for (Size read{ 0 }; read < _handlers.Num(); ++read)
			{
				if (_handlers[read] != nullptr)
				{
					_handlers[write++] = _handlers[read];
				}
			}
			while (_handlers.Num() > write)
			{
				_handlers.SwapRemove(_handlers.Num() - 1);
			}

			// 遅延接続を反映。
			for (Size i{ 0 }; i < _pendingConnections.Num(); ++i)
			{
				if (_pendingConnections[i] != nullptr)
				{
					_handlers.Add(_pendingConnections[i]);
				}
			}
			_pendingConnections.Reset();
		}

		void DisconnectAll() noexcept
		{
			for (Handler* const handler : _handlers)
			{
				if (handler != nullptr) { handler->_event = nullptr; }
			}
			for (Handler* const handler : _pendingConnections)
			{
				if (handler != nullptr) { handler->_event = nullptr; }
			}
			_handlers.Reset();
			_pendingConnections.Reset();
		}

		static void NullOut(TArray<Handler*>& list, Handler* handler) noexcept
		{
			for (Size i{ 0 }; i < list.Num(); ++i)
			{
				if (list[i] == handler) { list[i] = nullptr; return; }
			}
		}

		static void SwapRemoveFirst(TArray<Handler*>& list, Handler* handler) noexcept
		{
			for (Size i{ 0 }; i < list.Num(); ++i)
			{
				if (list[i] == handler) { list.SwapRemove(i); return; }
			}
		}

		TArray<Handler*> _handlers{};
		TArray<Handler*> _pendingConnections{};
		int _broadcasting{ 0 };
	};
}
