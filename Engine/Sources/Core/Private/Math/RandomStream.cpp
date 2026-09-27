#include <ZnCore/Math/RandomStream.h>
#include <random>

namespace zen
{
	namespace
	{
		// OS の CSPRNG(random_device)で種を作った mt19937_64。スレッドごとに独立。決定性は保証しない(Random.md §3-3)。
		std::mt19937_64& EntropyEngine() noexcept
		{
			static thread_local std::mt19937_64 s_engine{ []
			{
				std::random_device device{};
				std::seed_seq sequence{ device(), device(), device(), device(), device(), device(), device(), device() };
				return std::mt19937_64{ sequence };
			}() };
			return s_engine;
		}
	}

	RandomStream RandomStream::FromEntropy() noexcept
	{
		return RandomStream{ Random::Entropy64(), Random::Entropy64() };
	}

	namespace Random
	{
		uint32_t Entropy32() noexcept
		{
			return static_cast<uint32_t>(EntropyEngine()() >> 32);
		}

		uint64_t Entropy64() noexcept
		{
			return EntropyEngine()();
		}
	}
}
