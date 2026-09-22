#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr<ResStaticMesh> は kTypeId/基底に完全型が要る
#include <ZnCore/Containers/Array.h>
#include <cstdint>

namespace zen
{
	/**
	* ペイント植生(手置き)の永続化(Foliage.md M7: `FoliageInstanceStream` の第 1 形)。
	* インスタンス列 {x, y, z, yaw, scale}(ワールド座標・5 float 連結)を entity/prefab/level と一緒に保存し、
	* 描画は FoliageScatterRenderBinder(ペイント版)が同じ GPU 範囲へストリーミングする(1 本 = 1 スロット。
	* 生成 compute は元バッファをそのまま置く = CPU に個体は残らない)。
	* ブラシ編集 UI は未。Add/Clear で外部(スクリプト/操作)から編集できる。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Landscape/Foliage Painted")
	class ZNENGINE_API FoliagePaintedComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResStaticMesh>& Mesh() const noexcept { return _mesh; }
		void SetMesh(TResourcePtr<ResStaticMesh> mesh) noexcept { _mesh = mesh; MarkChanged(); }

		/** インスタンス数(5 float / 個)。 */
		[[nodiscard]] int32_t InstanceCount() const noexcept { return static_cast<int32_t>(_instanceData.Num() / 5); }
		[[nodiscard]] const TArray<float>& InstanceData() const noexcept { return _instanceData; }
		void AddInstance(float x, float y, float z, float yawRadians, float scale)
		{
			_instanceData.Add(x); _instanceData.Add(y); _instanceData.Add(z);
			_instanceData.Add(yawRadians); _instanceData.Add(scale);
			MarkChanged();
		}
		void ClearInstances() { _instanceData.Reset(); MarkChanged(); }

		[[nodiscard]] float CullDistance() const noexcept { return _cullDistance; }
		void SetCullDistance(float value) noexcept { _cullDistance = value; MarkChanged(); }
		[[nodiscard]] float FadeWidth() const noexcept { return _fadeWidth; }
		void SetFadeWidth(float value) noexcept { _fadeWidth = value; MarkChanged(); }
		[[nodiscard]] float WindStrengthScale() const noexcept { return _windStrengthScale; }
		void SetWindStrengthScale(float value) noexcept { _windStrengthScale = value; MarkChanged(); }
		[[nodiscard]] float WindSpeedScale() const noexcept { return _windSpeedScale; }
		void SetWindSpeedScale(float value) noexcept { _windSpeedScale = value; MarkChanged(); }
		[[nodiscard]] float ImpostorDistance() const noexcept { return _impostorDistance; }
		void SetImpostorDistance(float value) noexcept { _impostorDistance = value; MarkChanged(); }
		[[nodiscard]] float ImpostorFadeWidth() const noexcept { return _impostorFadeWidth; }
		void SetImpostorFadeWidth(float value) noexcept { _impostorFadeWidth = value; MarkChanged(); }

	private:
		ZNPROPERTY() TResourcePtr<ResStaticMesh> _mesh{ nullptr };
		// {x, y, z, yaw, scale} × N(ワールド座標)。
		ZNPROPERTY() TArray<float> _instanceData{};
		ZNPROPERTY() float _cullDistance{ 0.0f };
		ZNPROPERTY() float _fadeWidth{ 10.0f };
		ZNPROPERTY() float _windStrengthScale{ 1.0f };
		ZNPROPERTY() float _windSpeedScale{ 1.0f };
		// 八面体インポスタ(M6): この距離(m)より遠い個体はビルボードで描く(0 = 使わない)。±FadeWidth/2 で補完ディザ。
		ZNPROPERTY() float _impostorDistance{ 0.0f };
		ZNPROPERTY() float _impostorFadeWidth{ 10.0f };
	};
}
