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
	struct SpotLightEntry final
	{
		GpuSpotLight record{};
		bool castShadows{ true };
	};

	/** SpotLightFeature 内の 1 ライトを指す安定ハンドル(index+version)。 */
	using SpotLightHandle = dod::slot_map_key64<SpotLightEntry>;

	/**
	* スポットライトの FeatureProcessor(PointLightFeature と同型の保持型)。レコード(GpuSpotLight)を
	* slot_map で所有し、Acquire/Update/Release のハンドル API で増分更新して自前の GPU バッファ
	* (bindless SRV)へ upload する。ライティング/クラスタカリングが BufferSrv/LightCount を pull する。
	*
	* シャドウ割当の規約: Flush は **影を落とすライトを先頭に詰める**(casters-first)。これにより
	* 「シャドウスロット == ライト index」というシェーダの前提を保ったまま castShadows を尊重できる
	* (シャドウ側は先頭 ShadowCasterCount() 灯だけ影マップを作る)。
	*/
	class ZNRENDERER_API SpotLightFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"SpotLightFeature" };

		explicit SpotLightFeature(rhi::Device& device);

		SpotLightFeature(const SpotLightFeature&) = delete;
		SpotLightFeature& operator=(const SpotLightFeature&) = delete;

		[[nodiscard]] SpotLightHandle AcquireLight(const GpuSpotLight& record, bool castShadows);
		void UpdateLight(SpotLightHandle handle, const GpuSpotLight& record, bool castShadows);
		void ReleaseLight(SpotLightHandle handle);

		/**
		* **ゲーム側(結線層)の入口**(コマンド。RenderCommandList に `&SpotLightFeature::Set` / `::Remove` と値を積む)。
		* Set = その ID のライトを、無ければ作り、あれば置き換える。Remove = 外す(無い ID・世代違いは何もしない)。
		* ID → ハンドルの表はこの Feature が持つ。ハンドルの入口(AcquireLight …)は、描画側の内部とテストの物。
		*/
		void Set(SpotLightObjectId id, const GpuSpotLight& record, bool castShadows);
		void Remove(SpotLightObjectId id);
		/** コマンドで作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t ObjectCount() const noexcept { return _objects.Count(); }

		[[nodiscard]] uint32_t BufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t LightCount() const noexcept { return _gpu.Count(); }

		/** GPU バッファと同順(casters-first)の index 番目のレコードを返す。範囲外は false。 */
		[[nodiscard]] bool TryGetLight(uint32_t index, GpuSpotLight& outLight) const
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
		void Flush(); // 保持レコード → casters-first 連続配列 → GPU upload(変更時のみ)

		dod::slot_map<SpotLightEntry> _lights{};
		RenderObjectTable<SpotLightObjectId, SpotLightHandle> _objects{}; // RenderObjectId → ハンドル(packet 経路の描画物)
		std::vector<GpuSpotLight> _packed{};   // GPU バッファと同順(casters-first)。TryGetLight が引く
		uint32_t _shadowCasterCount{ 0 };
		TGpuUploadArray<GpuSpotLight> _gpu;
	};
}
