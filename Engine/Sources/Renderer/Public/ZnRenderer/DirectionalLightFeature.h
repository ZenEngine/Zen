#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnCore/Containers/SlotMap.h>
#include <cstdint>

namespace zen
{
	/**
	* 平行光源の影の範囲(場面の値。DirectionalLightComponent が持ち、結線が渡す。既定はコンポーネントの既定と同じ)。
	* 品質で変える分は描画側の倍率(CVar r.Shadow.DistanceScale)で、ここには入れない。
	*/
	struct DirectionalLightShadowSettings final
	{
		float distance{ 60.0f };             // 近景の影(カスケード)が届く距離(カメラから m)
		float farDistance{ 1500.0f };        // 遠景の影の受光範囲(カメラ中心の半径 m)
		float farReceiverHeight{ 300.0f };   // 遠景の影で、地形より高い受光面のために取る高さの余白(m)
		float farCasterReach{ 8000.0f };     // 遠景の影を落とす地形を太陽の側へ探しに行く距離の上限(m)
	};

	/** 保持レコード = GPU レコード + castShadows・影の範囲(CPU メタ。GPU レコードは詰め直し時のみ使う)。 */
	struct DirectionalLightEntry final
	{
		GpuDirectionalLight record{};
		bool castShadows{ true };
		DirectionalLightShadowSettings shadow{};
	};

	/** DirectionalLightFeature 内の 1 ライトを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using DirectionalLightHandle = dod::slot_map_key64<DirectionalLightEntry>;

	/**
	* 平行光源の FeatureProcessor(O3DE の DirectionalLightFeatureProcessor と同型)。
	* **保持型**: レコード(GpuDirectionalLight)を slot_map で所有し、Acquire/Update/Release のハンドル API で
	* 増分更新する。変更時のみ連続配列へ詰め直して自前の GPU バッファ(bindless SRV)へ upload する
	* (毎フレームの再収集/full-replace はしない)。draw packet は出さないので IRenderFeature ではない
	* (ライティングパスが BufferSrv/LightCount を pull して消費する)。
	*/
	class ZNRENDERER_API DirectionalLightFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"DirectionalLightFeature" };

		explicit DirectionalLightFeature(rhi::Device& device);

		DirectionalLightFeature(const DirectionalLightFeature&) = delete;
		DirectionalLightFeature& operator=(const DirectionalLightFeature&) = delete;

		/** ライトを登録し、以後の更新/解除に使う安定ハンドルを返す。 */
		[[nodiscard]] DirectionalLightHandle AcquireLight(const GpuDirectionalLight& record, bool castShadows,
			const DirectionalLightShadowSettings& shadow = {});

		/** レコード全体を更新する(色/強度/向き + castShadows + 影の範囲)。無効ハンドルは no-op。 */
		void UpdateLight(DirectionalLightHandle handle, const GpuDirectionalLight& record, bool castShadows,
			const DirectionalLightShadowSettings& shadow = {});

		/** ライトを外す。無効/解放済みハンドルは no-op(冪等)。 */
		void ReleaseLight(DirectionalLightHandle handle);

		/**
		* **ゲーム側(結線層)の入口**(コマンド。RenderCommandList に `&DirectionalLightFeature::Set` / `::Remove` と値を積む)。
		* Set = その ID のライトを、無ければ作り、あれば置き換える。Remove = 外す(無い ID・世代違いは何もしない)。
		* ID → ハンドルの表はこの Feature が持つ。ハンドルの入口(AcquireLight …)は、描画側の内部とテストの物。
		*/
		void Set(DirectionalLightObjectId id, const GpuDirectionalLight& record, bool castShadows,
			const DirectionalLightShadowSettings& shadow);
		void Remove(DirectionalLightObjectId id);
		/** コマンドで作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t ObjectCount() const noexcept { return _objects.Count(); }

		/** ライティングパスが pull する GPU 面(バッファ SRV と件数)。 */
		[[nodiscard]] uint32_t BufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t LightCount() const noexcept { return _gpu.Count(); }

		/**
		* 最初のライトのレコードを返す(スカイの太陽方向・イルミナンス連動用)。ライトが無ければ false。
		* 複数ある場合は保持順の先頭(=実質最初に登録されたもの)。
		*/
		[[nodiscard]] bool TryGetFirstLight(GpuDirectionalLight& outLight) const;

		/** 先頭ライト(太陽)が影を落とすか。ライト無しは false。CSM は先頭 DirectionalLight のみ対応。 */
		[[nodiscard]] bool FirstLightCastsShadows() const;

		/** 先頭ライト(太陽)の影の範囲。ライト無しは既定値。 */
		[[nodiscard]] DirectionalLightShadowSettings FirstLightShadowSettings() const;

	private:
		void Flush(); // 保持レコード → 連続配列 → GPU upload(変更時のみ呼ばれる)

		dod::slot_map<DirectionalLightEntry> _lights{};
		RenderObjectTable<DirectionalLightObjectId, DirectionalLightHandle> _objects{}; // RenderObjectId → ハンドル(packet 経路の描画物)
		TGpuUploadArray<GpuDirectionalLight> _gpu;
	};
}
