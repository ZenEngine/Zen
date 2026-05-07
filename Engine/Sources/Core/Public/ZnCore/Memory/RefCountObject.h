#pragma once
#include <atomic>
#include <cstdint>

namespace zen
{
	/**
	 * スレッドセーフな参照カウントを提供する基底クラス。
	 * TRefCountPtr と組み合わせて使用することを想定しています。
	 *
	 * コピー・ムーブは禁止しています。
	 * 参照カウントが 0 になったとき、Destroy() を呼び出します。
	 * デフォルトの Destroy() は delete this を呼び出しますが、
	 * サブクラスでオーバーライドすることでカスタムの削除処理を実装できます。
	 */
	class RefCountObject
	{
	public:
		RefCountObject() = default;
		virtual ~RefCountObject() = default;

		RefCountObject(const RefCountObject&) = delete;
		RefCountObject& operator=(const RefCountObject&) = delete;

		void AddRef() noexcept
		{
			_refCount.fetch_add(1, std::memory_order_relaxed);
		}

		void Release()
		{
			if (_refCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
			{
				Destroy();
			}
		}

		uint32_t GetRefCount() const noexcept
		{
			return _refCount.load(std::memory_order_relaxed);
		}

	protected:
		virtual void Destroy()
		{
			delete this;
		}

	private:
		mutable std::atomic<uint32_t> _refCount{ 0 };
	};
}
