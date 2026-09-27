#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* Material Parameter Collection(Docs/Design/MaterialParameterCollection.md)のランタイム資産。
	* 名前付きのスカラ/ベクトルパラメータの表と**現在値**(float4 レジスタ列)を持つ純 CPU データ。
	* 描画側(RenderIntegration の MaterialCollectionResidency)が値を GPU バッファへ写し、マテリアルは
	* パラメータブロックの参照欄からレジスタを引く。スクリプト(C#)は名前で値を書き換える
	* (SetScalar/SetVector = 世代が進み、次フレームの同期で GPU へ届く)。ゲームスレッド専用。
	*/
	class ResMaterialParameterCollection final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.MaterialParameterCollection");

		struct Parameter final
		{
			Guid parameterId{};
			String name{};
			uint32_t registerIndex{ 0 };
			uint32_t componentCount{ 1 }; // 1 = スカラ / 4 = ベクトル
		};

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;
		/** product blob から立ち上げる(LoadProduct の本体。テストの合成 blob もここを通す)。 */
		ZNENGINE_API bool LoadFromBlob(ProductStorage&& blob);

		[[nodiscard]] bool IsLoaded() const noexcept { return _registerCount > 0 || !_parameters.empty(); }
		[[nodiscard]] uint32_t RegisterCount() const noexcept { return _registerCount; }
		[[nodiscard]] Span<const Parameter> Parameters() const noexcept { return _parameters; }
		/** 現在値(float × 4 × レジスタ数)。 */
		[[nodiscard]] Span<const float> Values() const noexcept { return _values; }
		/** 値の世代(Set* で進む。描画側が前回同期した世代と比較して差分だけ書く)。 */
		[[nodiscard]] uint32_t Generation() const noexcept { return _generation; }

		/** 名前で引く(無ければ null)。 */
		[[nodiscard]] ZNENGINE_API const Parameter* FindParameter(StringView name) const noexcept;
		[[nodiscard]] ZNENGINE_API const Parameter* FindParameter(const Guid& parameterId) const noexcept;

		/** スカラ値(x 成分)を書く。未知の名前 = false。 */
		ZNENGINE_API bool SetScalar(StringView name, float value) noexcept;
		/** ベクトル値(x,y,z,w)を書く。未知の名前 = false。 */
		ZNENGINE_API bool SetVector(StringView name, float x, float y, float z, float w) noexcept;
		/** 現在値を読む(out = float[4]。スカラは x 以外 0)。未知の名前 = false。 */
		[[nodiscard]] ZNENGINE_API bool GetValue(StringView name, float* outXyzw) const noexcept;

	private:
		std::vector<Parameter> _parameters{};
		std::vector<float> _values{};
		uint32_t _registerCount{ 0 };
		uint32_t _generation{ 1 };
	};
}
