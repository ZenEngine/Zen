#pragma once

#include <concepts>

namespace zen
{
    template<typename T>
    concept Releasable = requires(T & x)
    {
        x.Release();
    };

    template<Releasable T>
    void SafeRelease(T*& ptr)
    {
        if (ptr)
        {
            ptr->Release();
            ptr = nullptr;
        }
    }

    template<typename T>
    class TRefCountPtr final
    {
    public:
        TRefCountPtr() noexcept
            : _ptr{ nullptr }
        {
        }

        template<typename U>
            requires std::convertible_to<U*, T*>
        TRefCountPtr(U* ptr, bool addRef = true)
            : _ptr{ ptr }
        {
            if (_ptr && addRef)
            {
                _ptr->AddRef();
            }
        }

        constexpr TRefCountPtr(decltype(nullptr)) noexcept
            : _ptr{ nullptr }
        {
        }


        TRefCountPtr(const TRefCountPtr& other)
            : _ptr{ other._ptr }
        {
            AddRef();
        }

        template<typename U>
            requires std::convertible_to<U*, T*>
        TRefCountPtr(const TRefCountPtr<U>& other)
            : _ptr{ other._ptr }
        {
            AddRef();
        }

        TRefCountPtr(TRefCountPtr&& other) noexcept
            : _ptr{ other._ptr }
        {
            other._ptr = nullptr;
        }

        template<typename U>
            requires std::convertible_to<U*, T*>
        TRefCountPtr(TRefCountPtr<U>&& other) noexcept
            : _ptr{ other._ptr }
        {
            other._ptr = nullptr;
        }

        ~TRefCountPtr()
        {
            Release();
        }

        TRefCountPtr& operator=(decltype(nullptr))
        {
            Release();
            return *this;
        }

        TRefCountPtr& operator=(T* other) noexcept
        {
            if (_ptr != other)
            {
                TRefCountPtr(other).Swap(*this);
            }
            return *this;
        }

        template<typename U>
            requires std::convertible_to<U*, T*>
        TRefCountPtr& operator=(U* other) noexcept
        {
            TRefCountPtr(other).Swap(*this);
            return *this;
        }

        TRefCountPtr& operator=(const TRefCountPtr& other) noexcept
        {
            if (_ptr != other._ptr)
            {
                TRefCountPtr(other).Swap(*this);
            }
            return *this;
        }

        template<typename U>
            requires std::convertible_to<U*, T*>
        TRefCountPtr& operator=(const TRefCountPtr<U>& other) noexcept
        {
            TRefCountPtr(other).Swap(*this);
            return *this;
        }

        TRefCountPtr& operator=(TRefCountPtr&& other) noexcept
        {
            TRefCountPtr(static_cast<TRefCountPtr&&>(other)).Swap(*this);
            return *this;
        }

        template<typename U>
            requires std::convertible_to<U*, T*>
        TRefCountPtr& operator=(TRefCountPtr<U>&& other) noexcept
        {
            TRefCountPtr(static_cast<TRefCountPtr<U>&&>(other)).Swap(*this);
            return *this;
        }

        [[nodiscard]] bool IsValid() const noexcept
        {
            return _ptr != nullptr;
        }

        [[nodiscard]] T* operator->() const noexcept
        {
            return _ptr;
        }

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return _ptr != nullptr;
        }

        [[nodiscard]] T* Get() const noexcept
        {
            return _ptr;
        }

        void Reset()
        {
            Release();
        }

        [[nodiscard]] T* const* GetAddress() const noexcept
        {
            return &_ptr;
        }

        [[nodiscard]] T** GetAddress() noexcept
        {
            return &_ptr;
        }

        [[nodiscard]] T** GetInitAddress() noexcept
        {
            *this = nullptr;
            return &_ptr;
        }

        [[nodiscard]] T* Detach() noexcept
        {
            T* ptr{ _ptr };
            _ptr = nullptr;
            return ptr;
        }

        void Swap(TRefCountPtr& ptr) noexcept
        {
            T* temp{ _ptr };
            _ptr = ptr._ptr;
            ptr._ptr = temp;
        }

        void Swap(TRefCountPtr&& ptr) noexcept
        {
            T* temp{ _ptr };
            _ptr = ptr._ptr;
            ptr._ptr = temp;
        }

    private:
        void AddRef()
        {
            if (_ptr != nullptr)
            {
                _ptr->AddRef();
            }
        }

        void Release()
        {
            // https://learn.microsoft.com/ja-jp/archive/msdn-magazine/2015/february/windows-with-c-com-smart-pointers-revisited
            T* temp = _ptr;
            if (temp != nullptr)
            {
                _ptr = nullptr;
                temp->Release();
            }
        }

        template<typename U>
        friend class TRefCountPtr;

        T* _ptr;
    };

    template<typename T, typename U>
    [[nodiscard]] inline bool operator==(const TRefCountPtr<T>& lhs, const TRefCountPtr<U>& rhs) noexcept
    {
        return lhs.Get() == rhs.Get();
    }

    template<typename T, typename U>
    [[nodiscard]] inline bool operator!=(const TRefCountPtr<T>& lhs, const TRefCountPtr<U>& rhs) noexcept
    {
        return lhs.Get() != rhs.Get();
    }

    template<typename T>
    [[nodiscard]] inline bool operator==(const TRefCountPtr<T>& lhs, decltype(nullptr)) noexcept
    {
        return lhs.Get() == nullptr;
    }

    template<typename T>
    [[nodiscard]] inline bool operator!=(const TRefCountPtr<T>& lhs, decltype(nullptr)) noexcept
    {
        return lhs.Get() != nullptr;
    }

    template<typename T>
    [[nodiscard]] inline bool operator==(decltype(nullptr), const TRefCountPtr<T>& rhs) noexcept
    {
        return nullptr == rhs.Get();
    }

    template<typename T>
    [[nodiscard]] inline bool operator!=(decltype(nullptr), const TRefCountPtr<T>& rhs) noexcept
    {
        return nullptr != rhs.Get();
    }

    template<typename T>
    [[nodiscard]] inline bool operator==(const TRefCountPtr<T>& lhs, T* rhs) noexcept
    {
        return lhs.Get() == rhs;
    }

    template<typename T>
    [[nodiscard]] inline bool operator!=(const TRefCountPtr<T>& lhs, T* rhs) noexcept
    {
        return lhs.Get() != rhs;
    }

    template<typename T>
    [[nodiscard]] inline bool operator==(T* lhs, const TRefCountPtr<T>& rhs) noexcept
    {
        return lhs == rhs.Get();
    }

    template<typename T>
    [[nodiscard]] inline bool operator!=(T* lhs, const TRefCountPtr<T>& rhs) noexcept
    {
        return lhs != rhs.Get();
    }
}
