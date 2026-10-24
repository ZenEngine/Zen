#include <ZnInput/PlayerInputRegistry.h>

namespace zen::input
{
	int32_t PlayerInputRegistry::Add(const PlayerInputDesc& desc)
	{
		const auto index{ static_cast<int32_t>(_players.size()) };
		_players.push_back(std::make_unique<PlayerInput>(index, desc));
		return index;
	}

	PlayerInput* PlayerInputRegistry::Get(const int32_t index) noexcept
	{
		return index >= 0 && static_cast<size_t>(index) < _players.size() ? _players[static_cast<size_t>(index)].get() : nullptr;
	}

	const PlayerInput* PlayerInputRegistry::Get(const int32_t index) const noexcept
	{
		return index >= 0 && static_cast<size_t>(index) < _players.size() ? _players[static_cast<size_t>(index)].get() : nullptr;
	}
}
