#pragma once
// 焼き込み配置の世代切り替えの**採用判断**(ProceduralLandscape.md §13.17.1 / ResourceGenerationSwap.md §2)。
// 焼き直し(エディタのライブ焼き / 保存時の本焼き / bake-placement)で新しい product がロードされても、PlacedInstancesComponent は
// すぐには新世代を指さない。描画と物理(= 採用単位)が**変わったセクタ一式**の準備を終えて Ready になって初めて
// component.SetPlaced(新世代)= 採用。準備待ち・失敗の間は旧配置(描画 + 当たり判定)をそのまま出し続ける。
// 各消費者は採用後、自分の同期点で準備済みの差分(変わったセクタの範囲 / Body)だけを差し替える。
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
	class ResPlacedInstances;

	/** 採用単位の消費者(描画・物理)。Prepare は冪等(毎フレーム呼ばれ得る)。準備は公開しない(旧配置を出し続ける)。 */
	class ZNENGINE_API IPlacedGenerationConsumer
	{
	public:
		virtual ~IPlacedGenerationConsumer() = default;
		/** next(ロード済みの新世代)への差分の準備。Ready = 公開するだけ。Failed = 採用しない(旧配置を維持)。 */
		[[nodiscard]] virtual GenerationPrepareState PreparePlacedGeneration(EntityHandle id, const ResPlacedInstances& next) = 0;
		/** その entity 向けに準備したものを捨てる(失敗 / さらに新しい要求で上書き / 参照先の変更)。 */
		virtual void DiscardPlacedGeneration(EntityHandle id) { (void)id; }
	};

	/**
	* per-world の採用判断(FrameBegin 位相 = 描画の flush・物理の poll より前)。消費者は初回の Sync / poll で RegisterConsumer する
	* (登録が無い World = プレビュー等は、描画 binder / 物理が従来どおり自分で新世代へ切り替える)。
	* **描画/物理の添付より先に Register する**(破棄が後 = 消費者の Unregister が生きている本体へ届く)。
	*/
	ZNCLASS()
	class ZNENGINE_API WorldPlacedGenerationAdoption final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		WorldPlacedGenerationAdoption(World& world, TickScheduler* tickScheduler, ResourceManager& resources);
		~WorldPlacedGenerationAdoption() override;

		WorldPlacedGenerationAdoption(const WorldPlacedGenerationAdoption&) = delete;
		WorldPlacedGenerationAdoption& operator=(const WorldPlacedGenerationAdoption&) = delete;

		void RegisterConsumer(IPlacedGenerationConsumer& consumer);
		void UnregisterConsumer(IPlacedGenerationConsumer& consumer);
		[[nodiscard]] size_t ConsumerCount() const noexcept { return _consumers.size(); }

		/** 1 回の採用判断(tick から毎フレーム。テスト/手動駆動は直接呼ぶ)。 */
		void Poll();

		struct Stats final
		{
			uint32_t adopted{ 0 };   // 採用した回数(累計)
			uint32_t rejected{ 0 };  // 準備失敗で採用しなかった回数(累計)
			uint32_t collapsed{ 0 }; // 準備中に新しい世代が来て古い要求を捨てた回数(累計)
			uint32_t waiting{ 0 };   // 直近の Poll で準備中だった entity 数
		};
		[[nodiscard]] const Stats& GetStats() const noexcept { return _stats; }

	private:
		struct Request final
		{
			const ResPlacedInstances* next{ nullptr }; // 要求中の新世代(同一性の比較だけに使う)
			uint32_t generation{ 0 };
			bool failed{ false };
		};

		World& _world;
		ResourceManager& _resources;
		TickScheduler* _tickScheduler{ nullptr };
		TickFunction _tick{};
		std::vector<IPlacedGenerationConsumer*> _consumers{};
		std::unordered_map<uint64_t, Request> _requests{}; // entity raw → 進行中の要求
		Stats _stats{};
	};
}
