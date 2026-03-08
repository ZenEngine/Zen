#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <atomic>
#include <type_traits>
#include <utility>

namespace zen
{
	/// \brief 参照カウントオブジェクトのインターフェース
	class IRefCountObject
	{
	protected:
		IRefCountObject() = default;
		virtual ~IRefCountObject() = default;

	public:
		virtual uint32_t AddRef() = 0;
		virtual uint32_t Release() = 0;

		IRefCountObject(const IRefCountObject&) = delete;
		IRefCountObject& operator=(const IRefCountObject&) = delete;
	};

	/// \brief 参照カウントポインタ
	/// \tparam T IRefCountObject を継承した型
	template<typename T>
	class RefCountPtr
	{
	private:
		T* _ptr;

		void InternalAddRef() const noexcept
		{
			if (_ptr != nullptr)
			{
				_ptr->AddRef();
			}
		}

		void InternalRelease() noexcept
		{
			T* temp = _ptr;
			if (temp != nullptr)
			{
				_ptr = nullptr;
				temp->Release();
			}
		}

		template<typename U>
		friend class RefCountPtr;

	public:
		RefCountPtr() noexcept
			: _ptr(nullptr)
		{
		}

		RefCountPtr(std::nullptr_t) noexcept
			: _ptr(nullptr)
		{
		}

		explicit RefCountPtr(T* ptr) noexcept
			: _ptr(ptr)
		{
			InternalAddRef();
		}

		RefCountPtr(const RefCountPtr& other) noexcept
			: _ptr(other._ptr)
		{
			InternalAddRef();
		}

		template<typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
		RefCountPtr(const RefCountPtr<U>& other) noexcept
			: _ptr(other._ptr)
		{
			InternalAddRef();
		}

		RefCountPtr(RefCountPtr&& other) noexcept
			: _ptr(other._ptr)
		{
			other._ptr = nullptr;
		}

		template<typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
		RefCountPtr(RefCountPtr<U>&& other) noexcept
			: _ptr(other._ptr)
		{
			other._ptr = nullptr;
		}

		~RefCountPtr() noexcept
		{
			InternalRelease();
		}

		RefCountPtr& operator=(std::nullptr_t) noexcept
		{
			InternalRelease();
			return *this;
		}

		RefCountPtr& operator=(T* ptr) noexcept
		{
			if (_ptr != ptr)
			{
				RefCountPtr(ptr).Swap(*this);
			}
			return *this;
		}

		RefCountPtr& operator=(const RefCountPtr& other) noexcept
		{
			if (_ptr != other._ptr)
			{
				RefCountPtr(other).Swap(*this);
			}
			return *this;
		}

		template<typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
		RefCountPtr& operator=(const RefCountPtr<U>& other) noexcept
		{
			RefCountPtr(other).Swap(*this);
			return *this;
		}

		RefCountPtr& operator=(RefCountPtr&& other) noexcept
		{
			RefCountPtr(static_cast<RefCountPtr&&>(other)).Swap(*this);
			return *this;
		}

		template<typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
		RefCountPtr& operator=(RefCountPtr<U>&& other) noexcept
		{
			RefCountPtr(static_cast<RefCountPtr<U>&&>(other)).Swap(*this);
			return *this;
		}

		void Swap(RefCountPtr& other) noexcept
		{
			T* temp = _ptr;
			_ptr = other._ptr;
			other._ptr = temp;
		}

		[[nodiscard]] T* Get() const noexcept
		{
			return _ptr;
		}

		T& operator*() const noexcept
		{
			return *_ptr;
		}

		T* operator->() const noexcept
		{
			return _ptr;
		}

		explicit operator bool() const noexcept
		{
			return _ptr != nullptr;
		}

		bool operator==(const RefCountPtr& other) const noexcept
		{
			return _ptr == other._ptr;
		}

		bool operator!=(const RefCountPtr& other) const noexcept
		{
			return _ptr != other._ptr;
		}

		bool operator==(T* ptr) const noexcept
		{
			return _ptr == ptr;
		}

		bool operator!=(T* ptr) const noexcept
		{
			return _ptr != ptr;
		}

		/// \brief 所有権を放棄して生ポインタを返す（Release は呼ばれない）
		[[nodiscard]] T* Detach() noexcept
		{
			T* ptr = _ptr;
			_ptr = nullptr;
			return ptr;
		}

		/// \brief 生ポインタを受け取る（AddRef を呼ばない）
		void Attach(T* ptr) noexcept
		{
			InternalRelease();
			_ptr = ptr;
		}

		/// \brief ポインタを解放する
		void Reset() noexcept
		{
			InternalRelease();
		}

		[[nodiscard]] T** GetAddressOf() noexcept
		{
			return &_ptr;
		}

		[[nodiscard]] T* const* GetAddressOf() const noexcept
		{
			return &_ptr;
		}

		/// \brief ポインタを解放してアドレスを返す（出力引数として使用）
		[[nodiscard]] T** ReleaseAndGetAddressOf() noexcept
		{
			InternalRelease();
			return &_ptr;
		}

		/// \brief 参照カウントをインクリメントせずに RefCountPtr を生成する
		static RefCountPtr<T> Create(T* ptr) noexcept
		{
			RefCountPtr<T> result;
			result.Attach(ptr);
			return result;
		}
	};

	/// \brief 参照カウント実装のミックスイン
	/// \tparam T IRefCountObject を継承したインターフェース型
	/// 使用例: class MyClass : public RefCounter<IMyInterface> { ... };
	template<typename T>
	class RefCounter : public T
	{
	private:
		std::atomic<uint32_t> _refCount;

	public:
		RefCounter()
			: _refCount(1)
		{
		}

		uint32_t AddRef() override
		{
			return ++_refCount;
		}

		uint32_t Release() override
		{
			uint32_t result = --_refCount;
			if (result == 0)
			{
				delete this;
			}
			return result;
		}
	};

	/// \brief RefCounter<T> を生成して RefCountPtr で返すファクトリ関数
	/// \tparam T 生成する型（RefCounter<TInterface> のような具体型）
	/// 使用例: auto ptr = MakeRefCounted<MyClass>(args...);
	template<typename T, typename... Args>
	[[nodiscard]] RefCountPtr<T> MakeRefCounted(Args&&... args)
	{
		return RefCountPtr<T>::Create(new T(std::forward<Args>(args)...));
	}

} // namespace zen
