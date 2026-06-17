#pragma once
#include <ZnCore/AssertionMacros.h>

#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace zen
{
	template<typename Signature>
	class TDelegate;

	/**
	* 単一キャストの型消去デリゲート。1つの callable(lambda / 関数 / メンバ関数)を束ねて呼ぶ。
	*
	* - シグネチャは関数型で書く: `TDelegate<int(float, bool)>`。
	* - SBO(インライン固定バッファ)で小さい callable はヒープ確保なし。超える場合のみヒープへ退避。
	* - **ムーブ専用**(コピー不可)。型消去オブジェクトは仮想ムーブ/破棄で安全に移動する(memcpy しない
	*   ので、非トリビアルなキャプチャを持つ lambda でも安全)。
	* - payload は持たない(lambda キャプチャで表現する)。
	*/
	template<typename R, typename... Args>
	class TDelegate<R(Args...)>
	{
		struct ICallable
		{
			virtual ~ICallable() = default;
			virtual R Invoke(Args... args) = 0;
			virtual void MoveTo(void* destination) noexcept = 0;
		};

		template<typename F>
		struct Callable final : ICallable
		{
			explicit Callable(F&& f) : _f{ std::move(f) } {}
			explicit Callable(const F& f) : _f{ f } {}

			R Invoke(Args... args) override
			{
				return static_cast<R>(_f(std::forward<Args>(args)...));
			}

			void MoveTo(void* destination) noexcept override
			{
				::new (destination) Callable{ std::move(_f) };
			}

			F _f;
		};

		// メンバ関数ポインタ込みのキャプチャ lambda が収まる程度の固定容量。
		static constexpr std::size_t BufferSize = 64;

		alignas(std::max_align_t) std::byte _storage[BufferSize];
		ICallable* _callable{ nullptr };

		[[nodiscard]] bool IsInline() const noexcept
		{
			return _callable == reinterpret_cast<const ICallable*>(&_storage);
		}

		template<typename F>
		void Emplace(F&& f)
		{
			using ConcreteCallable = Callable<std::decay_t<F>>;
			if constexpr (sizeof(ConcreteCallable) <= BufferSize && alignof(ConcreteCallable) <= alignof(std::max_align_t))
			{
				_callable = ::new (&_storage) ConcreteCallable{ std::forward<F>(f) };
			}
			else
			{
				_callable = new ConcreteCallable{ std::forward<F>(f) };
			}
		}

		void Destroy() noexcept
		{
			if (_callable)
			{
				if (IsInline())
				{
					_callable->~ICallable();
				}
				else
				{
					delete _callable;
				}
				_callable = nullptr;
			}
		}

		void MoveFrom(TDelegate&& other) noexcept
		{
			if (other._callable == nullptr)
			{
				_callable = nullptr;
			}
			else if (other.IsInline())
			{
				other._callable->MoveTo(&_storage);
				_callable = reinterpret_cast<ICallable*>(&_storage);
				other.Destroy();
			}
			else
			{
				// ヒープ確保ならポインタを盗む。
				_callable = other._callable;
				other._callable = nullptr;
			}
		}

	public:
		TDelegate() noexcept = default;
		~TDelegate() { Destroy(); }

		TDelegate(const TDelegate&) = delete;
		TDelegate& operator=(const TDelegate&) = delete;

		TDelegate(TDelegate&& other) noexcept { MoveFrom(std::move(other)); }
		TDelegate& operator=(TDelegate&& other) noexcept
		{
			if (this != &other)
			{
				Destroy();
				MoveFrom(std::move(other));
			}
			return *this;
		}

		[[nodiscard]] bool IsBound() const noexcept { return _callable != nullptr; }
		[[nodiscard]] explicit operator bool() const noexcept { return IsBound(); }

		void Unbind() noexcept { Destroy(); }

		/** バインド必須。未バインドで呼ぶとアサート。 */
		R Execute(Args... args) const
		{
			ZEN_ASSERT(_callable != nullptr);
			return _callable->Invoke(std::forward<Args>(args)...);
		}

		/** 未バインドなら何もしない(戻り値型があれば値初期化を返す)。 */
		R ExecuteIfBound(Args... args) const
		{
			if (_callable)
			{
				return _callable->Invoke(std::forward<Args>(args)...);
			}
			if constexpr (!std::is_void_v<R>)
			{
				return R{};
			}
		}

		//--- 生成 ---

		template<typename F>
		[[nodiscard]] static TDelegate CreateLambda(F&& functor)
		{
			TDelegate delegate;
			delegate.Emplace(std::forward<F>(functor));
			return delegate;
		}

		[[nodiscard]] static TDelegate CreateStatic(R (*function)(Args...))
		{
			return CreateLambda([function](Args... args) -> R { return function(std::forward<Args>(args)...); });
		}

		template<typename T>
		[[nodiscard]] static TDelegate CreateRaw(T* object, R (T::*method)(Args...))
		{
			return CreateLambda([object, method](Args... args) -> R { return (object->*method)(std::forward<Args>(args)...); });
		}

		template<typename T>
		[[nodiscard]] static TDelegate CreateRaw(const T* object, R (T::*method)(Args...) const)
		{
			return CreateLambda([object, method](Args... args) -> R { return (object->*method)(std::forward<Args>(args)...); });
		}

		/**
		* shared_ptr のオブジェクトへ weak バインドする。
		* オブジェクトが破棄されると自動的に失効し、Execute は no-op(戻り値型があれば値初期化を返す)。
		*/
		template<typename T>
		[[nodiscard]] static TDelegate CreateSp(const std::shared_ptr<T>& object, R (T::*method)(Args...))
		{
			std::weak_ptr<T> weak{ object };
			return CreateLambda([weak = std::move(weak), method](Args... args) -> R
			{
				if (const std::shared_ptr<T> locked{ weak.lock() })
				{
					return (locked.get()->*method)(std::forward<Args>(args)...);
				}
				if constexpr (!std::is_void_v<R>) { return R{}; }
			});
		}

		template<typename T>
		[[nodiscard]] static TDelegate CreateSp(const std::shared_ptr<T>& object, R (T::*method)(Args...) const)
		{
			std::weak_ptr<T> weak{ object };
			return CreateLambda([weak = std::move(weak), method](Args... args) -> R
			{
				if (const std::shared_ptr<T> locked{ weak.lock() })
				{
					return (locked.get()->*method)(std::forward<Args>(args)...);
				}
				if constexpr (!std::is_void_v<R>) { return R{}; }
			});
		}

		//--- バインド(代入) ---

		template<typename F>
		void BindLambda(F&& functor) { *this = CreateLambda(std::forward<F>(functor)); }

		void BindStatic(R (*function)(Args...)) { *this = CreateStatic(function); }

		template<typename T>
		void BindRaw(T* object, R (T::*method)(Args...)) { *this = CreateRaw(object, method); }

		template<typename T>
		void BindRaw(const T* object, R (T::*method)(Args...) const) { *this = CreateRaw(object, method); }

		template<typename T>
		void BindSp(const std::shared_ptr<T>& object, R (T::*method)(Args...)) { *this = CreateSp(object, method); }

		template<typename T>
		void BindSp(const std::shared_ptr<T>& object, R (T::*method)(Args...) const) { *this = CreateSp(object, method); }
	};
}
