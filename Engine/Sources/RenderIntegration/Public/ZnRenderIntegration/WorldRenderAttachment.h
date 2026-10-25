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

	private:
		// 宣言順=初期化順・破棄は逆順(binding → bridge → scene の順で死ぬ)。順序契約はこの並びが正。
		RenderScene _scene;           // render features の所有者
		RenderResourceBridge _bridge; // Guid→GPU 実体のキャッシュ群
		RenderSceneBinder _binding;   // World⇄Scene の結線(保持 handle の side table)
		std::unique_ptr<WorldPartitionRenderSink> _partitionSink; // binding より先に死ぬ(保持 handle を scene へ返す)
	};

	/**
	* World の描画添付を引く(**添付済みが前提**の文脈用。未添付は check 失敗)。
	* 「この World は描画添付を持つ」という前提を呼び出し側のコードに明示する。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API WorldRenderAttachment& GetWorldRenderAttachment(World& world);
}
