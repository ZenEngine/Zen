#pragma once
#include <ZnRenderer/RenderObjectId.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 描画物の ID(IdT = その種類の TRenderObjectId)→ Feature の内部の持ち物(Entry = 内部ハンドルなど)の表。Feature が 1 種類につき 1 つ持つ。
	* index で直接引く(producer 側の採番台帳と同じ index 空間)。世代で、遅着・再利用・二重の「外す」を弾く。
	* 表は Entry の中身を解放しない: 解放が要る所では、呼び手が渡す release(Entry&) を呼ぶ。
	*/
	/** 選択できる種類の表の中身(内部ハンドル + 選択中か。作り直した時に選択を付け直すために覚える)。 */
	template<class Handle>
	struct TSelectableRenderObject final
	{
		Handle handle{};
		bool selected{ false };
	};

	template<class IdT, class Entry>
	class RenderObjectTable final
	{
	public:
		/**
		* その ID の枠を用意する。戻り値 null = 捨てる(無効な ID / 旧世代宛ての遅着)。
		* outAcquire = true なら枠は空(Entry は既定値)で、呼び手が中身を作って入れる。false なら既存を更新する。
		* 同じ index を別の(古い)世代が占めていたら、release で中身を放してから新しい世代の枠にする
		* (producer は「外す」を先に送る約束なので、ここへ来るのは遅着だけ = 世代が小さい方を捨てる)。
		*/
		template<class ReleaseFn>
		[[nodiscard]] Entry* Prepare(const IdT id, bool& outAcquire, ReleaseFn&& release)
		{
			outAcquire = false;
			if (!id.IsValid())
			{
				return nullptr;
			}
			if (id.index >= _slots.size())
			{
				_slots.resize(static_cast<size_t>(id.index) + 1);
			}
			Slot& slot{ _slots[id.index] };
			if (slot.generation != 0 && slot.generation != id.generation)
			{
				if (id.generation < slot.generation)
				{
					return nullptr;
				}
				release(slot.entry);
				slot = Slot{};
				--_count;
			}
			if (slot.generation == 0)
			{
				slot.generation = id.generation;
				++_count;
				outAcquire = true;
			}
			return &slot.entry;
		}

		/** その ID の生きている枠(無ければ null。遅着も null)。 */
		[[nodiscard]] Entry* Find(const IdT id) noexcept
		{
			if (!id.IsValid() || id.index >= _slots.size() || _slots[id.index].generation != id.generation)
			{
				return nullptr;
			}
			return &_slots[id.index].entry;
		}
		[[nodiscard]] const Entry* Find(const IdT id) const noexcept
		{
			if (!id.IsValid() || id.index >= _slots.size() || _slots[id.index].generation != id.generation)
			{
				return nullptr;
			}
			return &_slots[id.index].entry;
		}

		/** 枠を外す(release で中身を放してから空に戻す)。無い ID / 世代違い(遅着・二重の「外す」)は false。 */
		template<class ReleaseFn>
		bool Remove(const IdT id, ReleaseFn&& release)
		{
			if (!id.IsValid() || id.index >= _slots.size() || _slots[id.index].generation != id.generation)
			{
				return false;
			}
			release(_slots[id.index].entry);
			_slots[id.index] = Slot{};
			--_count;
			return true;
		}

		/** 作ろうとして失敗した枠を空に戻す(Prepare が outAcquire = true で返した直後だけ。中身は放さない)。 */
		void Abandon(const IdT id) noexcept
		{
			if (id.IsValid() && id.index < _slots.size() && _slots[id.index].generation == id.generation)
			{
				_slots[id.index] = Slot{};
				--_count;
			}
		}

		/** 生きている枠の数。 */
		[[nodiscard]] size_t Count() const noexcept { return _count; }

	private:
		struct Slot final
		{
			uint32_t generation{ 0 }; // 0 = 空き
			Entry entry{};
		};

		std::vector<Slot> _slots{};
		size_t _count{ 0 };
	};
}
