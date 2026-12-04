#pragma once
#include <memory>
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnEngine/Entity/WorldSubsystem.h> // 基底(per-world サブシステム)
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

namespace zen
{
	class RenderSystem;
	class ResourceManager;
	class WorldPartitionRenderSink;
	class World;

	/**
	* World に添付する**描画アスペクト一式**(World の WorldSubsystem として合成ルートが添付する)。
	* World は Engine 層の文脈のまま(Renderer を知らない)、描画表現はこの添付物が後付けする
	* (O3DE の AzFramework::Scene に RPI::Scene をぶら下げる構図と同形)。
	*
	* 内部の寿命順は**メンバ宣言順(=初期化順・逆順破棄)で型として固定**:
	*  - binding が最初に死ぬ = 保持 handle を features(scene)へ返す時、scene はまだ生きている
	*  - bridge が scene より先に死ぬ = GPU 実体を破棄する時、参照していた instance は binding が返却済み
	* 全体は device(RenderSystem)より先に Detach すること(World dtor の残存 check が契約を守る)。
	* 生存中は World のデバッグ描画の受け口(World::SetDebugDrawSink)を自分の scene のキューにする(破棄で null へ戻す)。
	*/
	class ZNRENDERINTEGRATION_API WorldRenderAttachment final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(StaticTypeInfo)。フィールドは非公開(識別のみ)

	public:
		WorldRenderAttachment(World& world, RenderSystem& renderSystem, ResourceManager& resources);
		~WorldRenderAttachment() override;

		WorldRenderAttachment(const WorldRenderAttachment&) = delete;
		WorldRenderAttachment& operator=(const WorldRenderAttachment&) = delete;

		[[nodiscard]] RenderScene& Scene() noexcept { return _scene; }
		[[nodiscard]] const RenderScene& Scene() const noexcept { return _scene; }
		[[nodiscard]] RenderResourceBridge& Bridge() noexcept { return _bridge; }
		[[nodiscard]] RenderSceneBinder& Binding() noexcept { return _binding; }
		/** World Partition の静的ジオメトリの受け手(合成ルートが WorldPartitionSubsystem へ登録する)。 */
		[[nodiscard]] WorldPartitionRenderSink& PartitionSink() noexcept { return *_partitionSink; }

		// フレーム末処理(prevTransform 追従 + retire 済み旧 GPU 実体の破棄)は描画側の
		// RenderSystem::EndRenderFrame が駆動する(ゲーム側から描画シーンへの窓外書き込みを無くすため)。

		/**
		* 生きている描画添付の一覧(作った順。ゲームスレッド専用)。フレーム駆動側(EngineLoop)が、同期点で**全部の World を
		* 同じ手順で**流すために引く: 結線の flush・資産の準備と退役・スキニングの入力・準備の結果の配布。
		* プレビューやサムネイルの World も、持ち主が自分で flush / 適用せず、ここから同じ同期点に乗る(§7-7 の B1 (4))。
		*/
		[[nodiscard]] static Span<WorldRenderAttachment* const> Live() noexcept;
		/** 添付先の World(一覧から引いた側が、遅延破棄の flush などに使う)。 */
		[[nodiscard]] World& AttachedWorld() noexcept { return GetWorld(); }

		/** 今フレームのスキニングの入力の要求(ポーズの供給元と、LOD 選択の視点)。 */
		struct SkinFrameRequest final
		{
			const ISkinnedPoseSource* animation{ nullptr }; // null = ポーズ供給なし(bind pose)
			SkinnedLodView lodView{};
		};
		/**
		* 今フレームのスキニングの入力を求めるよう頼む(プレビュー・サムネイルの持ち主が、毎フレーム、同期点より前に呼ぶ)。
		* 次の同期点が 1 回だけ使って忘れる(animation は、その同期点まで生きていること)。頼まないフレームは、入力を求めない。
		* エディタ / ゲームの World はフレーム駆動側が自分で決めるので、呼ばない。
		*/
		void RequestSkinFrame(const ISkinnedPoseSource* animation, const SkinnedLodView& lodView) noexcept;
		/** 要求を取り出して忘れる(フレーム駆動側)。false = 今フレームは頼まれていない。 */
		[[nodiscard]] bool TakeSkinFrameRequest(SkinFrameRequest& out) noexcept;

	private:
		// 宣言順=初期化順・破棄は逆順(binding → bridge → scene の順で死ぬ)。順序契約はこの並びが正。
		RenderScene _scene;           // render features の所有者
		RenderResourceBridge _bridge; // Guid→GPU 実体のキャッシュ群
		RenderSceneBinder _binding;   // World⇄Scene の結線(保持 handle の side table)
		std::unique_ptr<WorldPartitionRenderSink> _partitionSink; // binding より先に死ぬ(保持 handle を scene へ返す)
		SkinFrameRequest _skinFrameRequest{};
		bool _hasSkinFrameRequest{ false };
	};

	/**
	* World の描画添付を引く(**添付済みが前提**の文脈用。未添付は check 失敗)。
	* 「この World は描画添付を持つ」という前提を呼び出し側のコードに明示する。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API WorldRenderAttachment& GetWorldRenderAttachment(World& world);
}
