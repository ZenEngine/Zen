#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager;            // ZnRenderCore/GpuUploadManager.h
	class MeshStreamer;                // ZnRenderer/MeshStreamer.h
	class IMeshPageSource;             // ZnRenderer/MeshStreamer.h
	class SkinnedMeshRenderResource;   // ZnRenderer/SkinnedMeshRenderResource.h
	class StaticMeshRenderResource;    // ZnRenderer/StaticMeshRenderResource.h
	struct RenderMeshView;             // ZnMeshCook/RenderMesh.h(cooked payload への非所有 view)
	struct SkinnedRenderMeshView;      // ZnMeshCook/SkinnedMesh.h
	struct LoadedSkinnedMeshLod;       // ZnMeshCook/SkinnedMesh.h(離散 LOD 1 段の view+しきい値)

	/**
	* メッシュ GPU 実体の **renderer 側ランタイム所有者**(プロセスで 1 個。RenderSystem 配下)。
	* RenderTextureSystem と同形: Engine の Res* は純 CPU データのままで、GPU 実体(頂点/インデックス/
	* メッシュレットバッファ)はここが identity+世代キーで所有し**全シーンが共有**する
	* (per-scene キャッシュではない=シーン間の VRAM 重複が構造的に無い)。
	*
	* **BLAS もここが所有する**: BLAS の寿命はメッシュ GPU 実体と一体(頂点バッファを参照する)ため、
	* per-scene の RayTracingScene には持たせず、mesh render resource キーで全シーンが共有する。
	* 参照が切れた BLAS の回収は tick ベースの sweep(BeginBlasUpdate 参照)。
	*
	* 寿命(§7-6): 静的メッシュの GPU 実体は、その世代の資産(ゲーム側の ResStaticMesh のインスタンス)と同じだけ生きる。
	* 再読み込みの新しい世代は新しいキーで別の実体になり、古い世代は、使う側がピンを放して資産が消えた時に Retire で退役する
	* (再読み込みの間も、古い世代で描き続けられる)。退役した実体は DrainRetired(フレーム末)で破棄する
	* (in-flight は RHI の遅延破棄が守る)。スキンメッシュも同じ規則(RetireSkinned)。
	*/
	class ZNRENDERER_API RenderMeshSystem final
	{
	public:
		RenderMeshSystem(rhi::Device& device, GpuUploadManager& uploads);
		~RenderMeshSystem();

		RenderMeshSystem(const RenderMeshSystem&) = delete;
		RenderMeshSystem& operator=(const RenderMeshSystem&) = delete;

		/**
		* cooked view から GPU 実体を解決する(常駐済みキーは既存を返すだけ)。
		* データ無し/GPU 生成失敗は nullptr(キャッシュしない=次回再試行)。
		* ページ化メッシュ(data.streaming.paged)は pageSource(ページ本体の読み出し元)が要る。登録の失敗(プール不足等)は
		* ログに出して nullptr(同じキーで再試行しても同じなので、失敗したキーは覚えて繰り返さない)。
		*/
		[[nodiscard]] const StaticMeshRenderResource* Resolve(
			const RenderAssetKey& key, const RenderMeshView& data, std::shared_ptr<IMeshPageSource> pageSource = nullptr);

		//------------------------------------------------------------------
		// 準備(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6): GPU 実体を作る重い仕事を、ゲーム側の同期点から
		// 切り離して描画フレームの頭(BeginFrame)で行う。ゲーム側は要求を出して待ち、結果(終わったキー)を受け取ってから結ぶ。
		//------------------------------------------------------------------

		/** 準備の要求 1 件。data は、要求した側が結果を受け取るまで生かす(ゲーム側の資産のピンが守る。描画側は写しを持たない)。 */
		struct PrepareRequest final
		{
			RenderAssetKey key{};
			const RenderMeshView* data{ nullptr };
			std::shared_ptr<IMeshPageSource> pageSource{}; // ページ化メッシュの読み出し元(無ければ null)
		};
		/** スキンメッシュの準備の要求 1 件。data / lods は、要求した側が結果を受け取るまで生かす(同じ約束)。 */
		struct SkinnedPrepareRequest final
		{
			RenderAssetKey key{};
			const SkinnedRenderMeshView* data{ nullptr };
			Span<const LoadedSkinnedMeshLod> lods{}; // 離散 LOD(LOD1..。空可)
		};
		/** 準備の結果 1 件(ok = GPU 実体ができた。false = 作れなかった / 取り消された)。skinned = スキンメッシュの要求の結果。 */
		struct PrepareResult final
		{
			RenderAssetKey key{};
			bool ok{ false };
			bool skinned{ false };
		};

		/** 準備済みの GPU 実体を引く(作らない)。無ければ nullptr。 */
		[[nodiscard]] const StaticMeshRenderResource* Find(const RenderAssetKey& key) const noexcept;
		/** 準備の要求を待ち行列へ積む(描画側の仕事。フレーム駆動側が、公開したフレームパケットの要求をここへ渡す)。 */
		void EnqueuePreparation(PrepareRequest request);
		void EnqueueSkinnedPreparation(SkinnedPrepareRequest request);
		/** 待ち行列の要求を先頭から準備する(BeginFrame が呼ぶ)。maxCount = 1 回に進める件数の上限(0 = 無制限)。 */
		void ProcessPreparations(uint32_t maxCount);
		/** 終わった準備の結果を out へ移す(フレーム駆動側が、描画の走っていない時に引き取ってゲーム側へ配る)。 */
		void TakePreparationResults(std::vector<PrepareResult>& out);
		/** 待ち行列に残っている要求の数(撮影・ロード画面が「揃った」を判定するのに使う)。 */
		[[nodiscard]] size_t PendingPreparationCount() const noexcept
		{
			return _pendingPreparations.size() + _pendingSkinnedPreparations.size();
		}

		/** メッシュのページストリーミング(Docs/Design/MeshStreaming.md)。描画フレームの頭に BeginFrame を呼ぶ。 */
		[[nodiscard]] MeshStreamer& Streamer() noexcept { return *_streamer; }
		[[nodiscard]] const MeshStreamer& Streamer() const noexcept { return *_streamer; }
		void BeginFrame();

		/** スキンメッシュ版。lods = 離散 LOD(LOD1..。空可。SkinnedMeshLod.md)。 */
		[[nodiscard]] const SkinnedMeshRenderResource* ResolveSkinned(
			const RenderAssetKey& key, const SkinnedRenderMeshView& data,
			Span<const LoadedSkinnedMeshLod> lods = Span<const LoadedSkinnedMeshLod>{});

		/** 解決済みのスキンメッシュの GPU 実体を引く(作らない)。無ければ nullptr。 */
		[[nodiscard]] const SkinnedMeshRenderResource* FindSkinned(const RenderAssetKey& key) const noexcept;

		/**
		* 指定 identity の全世代(静的・スキン)を retire する(資産が外れた時の回収)。対応する BLAS は即時破棄
		* (in-flight は RHI の遅延破棄が守る)。true = エントリがあった(呼び側が再バインドする)。
		*/
		bool Invalidate(const Guid& id);
		/**
		* 静的メッシュの 1 世代を retire する(その世代の資産がゲーム側で消えた)。BLAS は即時破棄、その世代の準備待ちの要求は
		* 取り消す。true = エントリがあった。同じキーで何度呼んでもよい。
		*/
		bool Retire(const RenderAssetKey& key);
		/** スキンメッシュの全世代を retire する(Guid 単位の即時回収。テスト・ツール用)。静的メッシュには触れない。true = エントリがあった。 */
		bool InvalidateSkinned(const Guid& id);
		/** スキンメッシュの 1 世代を retire する(その世代の資産がゲーム側で消えた)。その世代の準備待ちの要求は取り消す。 */
		bool RetireSkinned(const RenderAssetKey& key);

		/** retire 済み GPU 実体の実破棄(フレーム末。複数シーンの bridge が呼んでも安全=2 回目以降は空)。 */
		void DrainRetired();

		//------------------------------------------------------------------
		// BLAS(レイトレース。RayTracingScene が per-scene の収集時に引く)
		//------------------------------------------------------------------

		/** mesh render resource 1 個ぶんの BLAS スロット(生成/ビルドは RayTracingScene が担う)。 */
		struct BlasEntry final
		{
			rhi::AccelStructHandle handle{};
			rhi::BufferHandle vertexBuffer{}; // 世代込みハンドルでリソース再利用(ポインタ再割当)を検出する
			uint64_t resourceSerial{ 0 };     // 同上(ページ化メッシュは頂点バッファ = 共有プールなのでハンドルでは見分けられない)
			uint64_t lastUsedTick{ 0 };       // 最後に参照された BLAS tick(sweep のマーク)
			uint64_t builtFrame{ 0 };         // ビルドを記録した Device::FrameCount(scratch 解放の判定用)
			bool built{ false };
			bool scratchReleased{ false };    // ビルド後に scratch を返した(静的メッシュは作り直さないので保持しない)
			bool compacted{ false };          // handle は詰め直した BLAS(以後は詰め直さない)
			// 詰め直す前の BLAS。コピーを記録したフレーム(retireFrame)が終わってから BeginBlasUpdate が破棄する。
			rhi::AccelStructHandle retiringSource{};
			uint64_t retireFrame{ 0 };
			// RayTracingScene の収集が「このシーンの TLAS が使う BLAS の一覧」へ載せた tick(1 回の収集で 1 回だけ載せる重複除去。
			// tick は収集ごとに一意 = シーンごとに別の値なので、複数シーンが同じエントリを使っても互いに邪魔しない)。
			uint64_t listedTick{ 0 };
		};

		/**
		* per-scene の RT 収集 1 回ぶんの tick を進めて返す(収集した BLAS は lastUsedTick=戻り値で
		* マークする)。同時に、参照が途絶えたエントリ(lastUsedTick が kBlasRetireTicks より古い)を
		* 破棄する。tick 猶予にするのは複数シーンが同一フレームに収集するため
		* (per-frame 即時 sweep だとシーン A の sweep がシーン B の BLAS を壊す)。
		* あわせて、ビルドを記録したフレームが終わった BLAS の scratch を返す(Device::ReleaseAccelStructScratch)。
		*/
		[[nodiscard]] uint64_t BeginBlasUpdate();

		/** エントリの BLAS(詰め直し前の回収待ちも含む)を破棄して空に戻す(頂点バッファの差し替えで作り直すとき)。 */
		void ResetBlas(BlasEntry& entry);

		/** BLAS スロットを取得する(無ければ空スロットを作る)。 */
		[[nodiscard]] BlasEntry& AccessBlas(const StaticMeshRenderResource& mesh);

		/**
		* 据え置いた TLAS(RayTracingScene の据え置き。Docs/Design/RayTracing.md §1.2)が使う BLAS がまだ同じ実体かを確かめ、同じなら
		* sweep の印(lastUsedTick = tick)を付ける。false = エントリが無い(回収・Invalidate 済み)・BLAS が作り直された(ResetBlas・
		* 詰め直し)・頂点バッファが変わった = 据え置いた TLAS は使えない(呼び側は収集し直す)。エントリは作らない。
		* mesh は InvalidateSerial が収集のときから変わっていない間だけ有効(Invalidate の後は DrainRetired で破棄されうる)。
		*/
		[[nodiscard]] bool TouchBlas(const StaticMeshRenderResource& mesh, rhi::AccelStructHandle expected, uint64_t tick);

		/**
		* Invalidate / Retire が実体を retire した回数。据え置いた TLAS は、収集のときと値が違えば使わない
		* (retire した実体の BLAS は即時破棄され、実体も DrainRetired で消える = 一覧のポインタを辿れない)。
		*/
		[[nodiscard]] uint64_t InvalidateSerial() const noexcept { return _invalidateSerial; }

		/** 生存 BLAS 数(統計/テスト用)。 */
		[[nodiscard]] size_t BlasCount() const noexcept { return _blas.size(); }

		/** 参照が途絶えた BLAS を保持する猶予 tick 数(= シーン数 × フレーム数のマージン)。 */
		static constexpr uint64_t kBlasRetireTicks{ 8 };

		[[nodiscard]] size_t Count() const noexcept { return _meshes.size() + _skinned.size(); }

		/** GPU 実体からキー(資産の Guid・世代)を逆引きする(診断のダンプ用。線形探索)。無ければ nullptr。 */
		[[nodiscard]] const RenderAssetKey* FindKeyOf(const StaticMeshRenderResource* mesh) const noexcept
		{
			for (const auto& [key, value] : _meshes)
			{
				if (value.get() == mesh) { return &key; }
			}
			return nullptr;
		}

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		std::unordered_map<RenderAssetKey, std::unique_ptr<StaticMeshRenderResource>, RenderAssetKeyHash> _meshes{};
		std::unordered_map<RenderAssetKey, std::unique_ptr<SkinnedMeshRenderResource>, RenderAssetKeyHash> _skinned{};
		std::vector<std::unique_ptr<StaticMeshRenderResource>> _retiredMeshes{};
		std::vector<std::unique_ptr<SkinnedMeshRenderResource>> _retiredSkinned{};
		std::unordered_map<const StaticMeshRenderResource*, BlasEntry> _blas{};
		uint64_t _blasTick{ 0 };
		uint64_t _invalidateSerial{ 0 };
		std::unique_ptr<MeshStreamer> _streamer{};
		std::unordered_map<RenderAssetKey, bool, RenderAssetKeyHash> _failedPaged{}; // 登録に失敗したページ化メッシュ(繰り返さない)
		std::vector<PrepareRequest> _pendingPreparations{};  // 準備待ち(到着順)
		std::vector<SkinnedPrepareRequest> _pendingSkinnedPreparations{}; // スキンメッシュの準備待ち(到着順。静的メッシュの後に処理する)
		std::vector<PrepareResult> _preparationResults{};    // 終わった準備(TakePreparationResults が引き取るまで)
	};
}
