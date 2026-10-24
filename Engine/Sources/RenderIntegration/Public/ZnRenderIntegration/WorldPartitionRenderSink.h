#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnWorldPartition/WorldPartitionSubsystem.h>
#include <ZnRenderer/MeshFeature.h>

#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class WorldRenderAttachment;

	/**
	* World Partition の静的ジオメトリ(Entity を作らない個体)を描画へ登録する受け手(FastGeo 相当。Docs/Design/WorldPartition.md §14.6)。
	* StaticMeshComponent の結線と同じ境界(MeshFeature の AcquireMesh / ReleaseMesh、マテリアルの解決規則 ResolveSlotMaterials)を通す
	* = 描画の内部にこの経路専用の分岐は無い。メッシュの個体なのでレイトレーシングの TLAS(MeshFeature::Instances)にも入る。
	*
	* - PrepareCell: メッシュとマテリアルが使えるまで待つ(初回はロードを要求する)。揃ったら true
	* - AddCell: 同期窓の中で AcquireMesh(準備済みなので失敗しない)
	* - RemoveCell: ReleaseMesh。ReleaseCell: 準備の結果を捨てる
	* 対象外(今の段): ピッキング id(Entity が無いので選択の対象外)・ホットリロードへの追従(cooked の実行で使う経路)。
	*/
	class ZNRENDERINTEGRATION_API WorldPartitionRenderSink final : public wp::IStaticGeometrySink
	{
	public:
		explicit WorldPartitionRenderSink(WorldRenderAttachment& attachment);
		~WorldPartitionRenderSink() override;
		WorldPartitionRenderSink(const WorldPartitionRenderSink&) = delete;
		WorldPartitionRenderSink& operator=(const WorldPartitionRenderSink&) = delete;

		[[nodiscard]] const char8_t* SinkName() const noexcept override { return u8"Render"; }
		[[nodiscard]] bool PrepareCell(uint32_t cell, const wp::StaticGeometryChunk& chunk) override;
		void AddCell(uint32_t cell, const wp::StaticGeometryChunk& chunk) override;
		void RemoveCell(uint32_t cell) override;
		void ReleaseCell(uint32_t cell) override;

		/** 描画に登録している個体の数(試験・統計)。 */
		[[nodiscard]] uint32_t GetRegisteredInstanceCount() const noexcept;

	private:
		struct CellBinding;

		WorldRenderAttachment& _attachment;
		std::unordered_map<uint32_t, std::unique_ptr<CellBinding>> _cells{};
	};
}
