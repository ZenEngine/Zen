#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnCore/Containers/SlotMap.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/** 保持レコード = GPU レコード + castShadows(CPU メタ)。 */
	struct PointLightEntry final
	{
		GpuPointLight record{};
		bool castShadows{ true };
	};

	/** PointLightFeature 内の 1 ライトを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using PointLightHandle = dod::slot_map_key64<PointLightEntry>;

	/**
	* ポイントライトの FeatureProcessor(O3DE の PointLightFeatureProcessor と同型)。
	* **保持型**: レコード(GpuPointLight)を slot_map で所有し、Acquire/Update/Release のハンドル API で
	* 増分更新する。変更時のみ連続配列へ詰め直して自前の GPU バッファ(bindless SRV)へ upload する
	* (毎フレームの再収集/full-replace はしない)。draw packet は出さないので IRenderFeature ではない
	* (ライティングパスが BufferSrv/LightCount を pull して消費する)。
	*
	* シャドウ割当の規約: Flush は **影を落とすライトを先頭に詰める**(casters-first)。ポイント影は先頭
	* 1 灯のみ対応で、caster が居れば index 0 が caster になる(シェーダの「light 0 = point shadow」前提と一致)。
	*/
	class ZNRENDERER_API PointLightFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"PointLightFeature" };

		explicit PointLightFeature(rhi::Device& device);

		PointLightFeature(const PointLightFeature&) = delete;
		PointLightFeature& operator=(const PointLightFeature&) = delete;

		/** ライトを登録し、以後の更新/解除に使う安定ハンドルを返す。 */
		[[nodiscard]] PointLightHandle AcquireLight(const GpuPointLight& record, bool castShadows);

		/** レコード全体を更新する(色/強度/位置/半径 + castShadows)。無効ハンドルは no-op。 */
		void UpdateLight(PointLightHandle handle, const GpuPointLight& record, bool castShadows);

		/** ライトを外す。無効/解放済みハンドルは no-op(冪等)。 */
		void ReleaseLight(PointLightHandle handle);

		/**
		* **ゲーム側(結線層)の入口**(コマンド。RenderCommandList に `&PointLightFeature::Set` / `::Remove` と値を積む)。
		* Set = その ID のライトを、無ければ作り、あれば置き換える。Remove = 外す(無い ID・世代違いは何もしない)。
		* ID → ハンドルの表はこの Feature が持つ。ハンドルの入口(AcquireLight …)は、描画側の内部とテストの物。
		*/
		void Set(PointLightObjectId id, const GpuPointLight& record, bool castShadows);
		void Remove(PointLightObjectId id);
		/** コマンドで作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t ObjectCount() const noexcept { return _objects.Count(); }

		/** ライティングパスが pull する GPU 面(バッファ SRV と件数)。 */
		[[nodiscard]] uint32_t BufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t LightCount() const noexcept { return _gpu.Count(); }

		/** GPU バッファと同順(casters-first)の index 番目のレコードを返す。範囲外は false。 */
		[[nodiscard]] bool TryGetLight(uint32_t index, GpuPointLight& outLight) const
		{
			if (index >= _packed.size())
			{
				return false;
			}
			outLight = _packed[index];
			return true;
		}

		/** 影を落とすライトの数(GPU バッファ先頭からこの数だけが caster)。 */
		[[nodiscard]] uint32_t ShadowCasterCount() const noexcept { return _shadowCasterCount; }

	private:
		void Flush(); // 保持レコード → casters-first 連続配列 → GPU upload(変更時のみ呼ばれる)

		dod::slot_map<PointLightEntry> _lights{};
		RenderObjectTable<PointLightObjectId, PointLightHandle> _objects{}; // RenderObjectId → ハンドル(packet 経路の描画物)
		std::vector<GpuPointLight> _packed{};   // GPU バッファと同順(casters-first)。TryGetLight が引く
		uint32_t _shadowCasterCount{ 0 };
		TGpuUploadArray<GpuPointLight> _gpu;
	};
}
