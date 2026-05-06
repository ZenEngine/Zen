#pragma once
#include <memory>
#include <vector>
#include <queue>
#include <mutex>
#include <utility>

namespace zen::rhi
{
	template<typename T, class... Args>
	concept PoolFactoryConcepts = requires(T* element, Args&&... args)
	{
		{ T::CreateObject(std::forward<decltype(args)>(args)...) } -> std::same_as<T*>;
	};

	template<PoolFactoryConcepts T>
	class TObjectPool final
	{
	public:
		using element_type = T;

		TObjectPool() = default;

		TObjectPool(const TObjectPool&) = delete;
		TObjectPool& operator=(const TObjectPool&) = delete;

		template<typename... Args>
		element_type* Rent(Args&&... args)
		{
			std::lock_guard <std::mutex> lock{ _mutex };
			element_type* element{ nullptr };
			if (!_availables.empty())
			{
				element = _availables.front();
				_availables.pop();
			}

			if (element == nullptr)
			{

			}

			return element;
		}

		void Return(element_type* element)
		{
			std::lock_guard <std::mutex> lock{ _mutex };
			_availables.push(element);
		}

	private:
		std::vector<std::unique_ptr<element_type>> _elements;
		std::queue<element_type*> _availables;
		std::mutex _mutex;
	};
	// @TODO: LockFreeな実装も検討する。

}