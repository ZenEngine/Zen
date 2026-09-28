#pragma once
// 地形資産の世代切り替えの**採用判断**(Docs/Design/ResourceGenerationSwap.md §2.1/§2.3/§2.5)。
// reload(保存 → 再 cook / ライブ cook)で新世代の ResTerrain がロードされても、TerrainComponent はすぐには
// 新世代を指さない。描画(GPU 実体)と物理(HeightField 形状)= 採用単位の全消費者が「公開するだけの状態(Ready)」
// になって初めて component.SetTerrain(新世代)= 採用。片方でも失敗したら両方とも旧世代を維持する。
// 各消費者の切り替え(インスタンス差し替え / Body の登録・除去)は採用後にそれぞれ自分の同期点で行う。
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/GenerationAdoption.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class ResourceManager;
	class ResTerrain;

	/** 地形の準備状態 = 共通の世代切り替えの語彙(焼き込み配置と同じ)。 */
	using TerrainGenerationPrepareState = GenerationPrepareState;

	/**
	* 採用単位の消費者(描画・物理)+ 採用を止められる従属消費者(編集セッション)。
	* Prepare は冪等(毎フレーム呼ばれ得る。準備済みなら即 Ready)。準備は「公開しない」こと(旧世代を使い続ける)。
	*/
	class ZNENGINE_API ITerrainGenerationConsumer
	{
	public:
		virtual ~ITerrainGenerationConsumer() = default;
		/** next(ロード済みの新世代)の準備。Ready = 公開するだけ。Failed = 採用しない。 */
		[[nodiscard]] virtual TerrainGenerationPrepareState PrepareTerrainGeneration(EntityHandle id, const ResTerrain& next) = 0;
		/** その entity 向けに準備したものを捨てる(失敗 / さらに新しい要求で上書き / 参照先の変更)。 */
		virtual void DiscardTerrainGeneration(EntityHandle id) { (void)id; }
		/**
		* 今このフレームで採用してよいか(§2.5 の暫定条件: 編集セッションがストローク中 / 読み戻し待ちなら false =
		* 確定してアイドルになるまで採用を待つ)。準備は進めてよい。
		*/
		[[nodiscard]] virtual bool CanAdoptTerrainGeneration(EntityHandle id) const { (void)id; return true; }
	};

	/**
	* per-world の採用判断(FrameBegin 位相 = 描画の flush・物理の poll より前に 1 回)。
	* 消費者は自分の Initialize / 初回同期で <see cref="RegisterConsumer"/> する(登録が無ければ何も採用しない =
	* 描画 binder が従来どおり自分で切り替える)。**描画/物理の添付より先に Register する**(破棄が後 = 消費者の
	* Unregister が生きている本体へ届く)。
	*/
	ZNCLASS()
	class ZNENGINE_API WorldTerrainGenerationAdoption final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		WorldTerrainGenerationAdoption(World& world, TickScheduler* tickScheduler, ResourceManager& resources);
		~WorldTerrainGenerationAdoption() override;

		WorldTerrainGenerationAdoption(const WorldTerrainGenerationAdoption&) = delete;
		WorldTerrainGenerationAdoption& operator=(const WorldTerrainGenerationAdoption&) = delete;

		void RegisterConsumer(ITerrainGenerationConsumer& consumer);
		void UnregisterConsumer(ITerrainGenerationConsumer& consumer);
		[[nodiscard]] size_t ConsumerCount() const noexcept { return _consumers.size(); }

		/** 1 回の採用判断(tick から毎フレーム。テスト/手動駆動は直接呼ぶ)。 */
		void Poll();

		struct Stats final
		{
			uint32_t adopted{ 0 };  // 採用した回数(累計)
			uint32_t rejected{ 0 }; // 準備失敗で採用しなかった回数(累計)
			uint32_t waiting{ 0 };  // 直近の Poll で準備中 / 採用待ちだった entity 数
		};
		[[nodiscard]] const Stats& GetStats() const noexcept { return _stats; }

	private:
		struct Request final
		{
			const ResTerrain* next{ nullptr }; // 要求中の新世代(同一性の比較だけに使う)
			uint32_t generation{ 0 };
			bool failed{ false };
			bool waitLogged{ false };
		};

		World& _world;
		ResourceManager& _resources;
		TickScheduler* _tickScheduler{ nullptr };
		TickFunction _tick{};
		std::vector<ITerrainGenerationConsumer*> _consumers{};
		std::unordered_map<uint64_t, Request> _requests{}; // entity raw → 進行中の要求
		Stats _stats{};
	};
}
