#pragma once
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Misc/StringId.h>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <unordered_map>

namespace zen
{
	/**
	* RenderGraph の Blackboard(フレーム寿命の key-value ストア。UE RDG の FRDGBlackboard 相当)。
	*
	* パスを跨いで「論理リソースの現在のハンドル」を共有する。version-less ハンドル(Read/Write が
	* 最新版へ自動束縛)により**同一リソースの版ズレ**は存在しないが、SceneColor のように
	* **物理リソース自体が差し替わる**(ライティング出力 → 雲合成出力 → TAA 履歴)論理リソースは、
	* 「今どのハンドルか」の共有が必要 — それがここの仕事。
	*
	* 規約:
	*  - key は StringId(エンジン慣習)。正準リソース名は発行側(RenderPipeline)が定義する
	*  - 論理リソースを**新しい物理リソースへ差し替えたパスは必ず Set し直す**
	*  - 値は trivially copyable な小さな構造体(ハンドル束)のみ。寿命はグラフと同じ 1 フレーム
	*
	* 型安全はサイズ検査のみ(key と型の対応は発行側の規約)。単一スレッド前提(グラフ構築と同じ)。
	*/
	class RenderGraphBlackboard final
	{
	public:
		static constexpr size_t kMaxEntrySize{ 64 };

		/** 発行/更新(同 key への Set は上書き=「現在のハンドル」の差し替え)。 */
		template<typename T>
		void Set(StringId key, const T& value)
		{
			static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>,
				"Blackboard の値はハンドル束(POD)のみ");
			static_assert(sizeof(T) <= kMaxEntrySize, "Blackboard エントリの上限(64B)を超えている");
			Entry& entry{ _entries[key] };
			entry.size = static_cast<uint32_t>(sizeof(T));
			std::memcpy(entry.bytes, &value, sizeof(T));
		}

		/** 取得。未発行/サイズ不一致(=型違い)は Expects で落とす(発行忘れの早期検出)。 */
		template<typename T>
		[[nodiscard]] T Get(StringId key) const
		{
			static_assert(std::is_trivially_copyable_v<T>);
			const auto it{ _entries.find(key) };
			ZEN_EXPECTS(it != _entries.end());          // 未発行(発行パスより前に読んでいる)
			ZEN_EXPECTS(it->second.size == sizeof(T));  // サイズ不一致(key と型の対応ミス)
			T value;
			std::memcpy(&value, it->second.bytes, sizeof(T));
			return value;
		}

		template<typename T>
		[[nodiscard]] bool TryGet(StringId key, T& outValue) const
		{
			static_assert(std::is_trivially_copyable_v<T>);
			const auto it{ _entries.find(key) };
			if (it == _entries.end() || it->second.size != sizeof(T))
			{
				return false;
			}
			std::memcpy(&outValue, it->second.bytes, sizeof(T));
			return true;
		}

		[[nodiscard]] bool Contains(StringId key) const { return _entries.contains(key); }

	private:
		struct Entry final
		{
			uint32_t size{ 0 };
			uint8_t bytes[kMaxEntrySize]{}; // 出し入れは memcpy なのでアライン指定は不要
		};

		std::unordered_map<StringId, Entry> _entries{};
	};
}
