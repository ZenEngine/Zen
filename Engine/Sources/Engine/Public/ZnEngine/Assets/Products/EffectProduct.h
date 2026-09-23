#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* エフェクト資産(Zen.Effect)の product の wire 宣言(Docs/Design/EffectSystem.md §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(EffectCooker → 生成 EffectProductWriter)、読み手は ResEffect。GPU 実体は Renderer の EffectFeature が作る。
	*
	* - Part のカーネル(Update / Init / Evaluate の DXIL)は bulk chunk(CAS)。無いものは kEffectNoChunk。
	*   全 Effect 共通の固定カーネル(Reset / Spawn / Finalize)はエンジンのシェーダビルド(Passes/EffectSimulation.slang)。
	* - パラメータ領域の初期内容は bytes[paramOffset .. paramOffset+paramSize)(Part ごと)。
	* - バッファの大きさ・表示 SoA の配置は cook が決めた値(EffectSimulation.slang の骨格と一致させる)。
	*/
	inline constexpr uint32_t kEffectNoChunk = 0xFFFFFFFFu;
	inline constexpr uint32_t kEffectNoOffset = 0xFFFFFFFFu;

	/** Part 1 つ(粒の集団)。 */
	ZNSTRUCT(Product)
	struct EffectProductPart final
	{
		ZNPROPERTY(Field = 1)
		Guid id{};

		/** 同時に存在できる粒の最大数。 */
		ZNPROPERTY(Field = 2)
		uint32_t capacity{ 0 };

		/** 保存属性 SoA / 表示 SoA / list buffer のバイト数。 */
		ZNPROPERTY(Field = 3)
		uint32_t particleBufferBytes{ 0 };

		ZNPROPERTY(Field = 4)
		uint32_t displayBufferBytes{ 0 };

		ZNPROPERTY(Field = 5)
		uint32_t listBufferBytes{ 0 };

		/** パラメータ領域の初期内容(EffectProduct::bytes 内の範囲)。 */
		ZNPROPERTY(Field = 6)
		uint32_t paramOffset{ 0 };

		ZNPROPERTY(Field = 7)
		uint32_t paramSize{ 0 };

		/** Update / Init / Evaluate カーネルの bulk chunk 番号。 */
		ZNPROPERTY(Field = 8)
		uint32_t updateChunk{ kEffectNoChunk };

		ZNPROPERTY(Field = 9)
		uint32_t initChunk{ kEffectNoChunk };

		ZNPROPERTY(Field = 10)
		uint32_t evaluateChunk{ kEffectNoChunk };

		/** 表示 SoA 内の各属性の先頭バイト(無ければ kEffectNoOffset)。要素 i は先頭 + i × 要素サイズ。 */
		ZNPROPERTY(Field = 11)
		uint32_t displayPosition{ kEffectNoOffset }; // float3

		ZNPROPERTY(Field = 12)
		uint32_t displayColor{ kEffectNoOffset }; // float4

		ZNPROPERTY(Field = 13)
		uint32_t displaySize{ kEffectNoOffset }; // float2

		ZNPROPERTY(Field = 14)
		uint32_t displayRotation{ kEffectNoOffset }; // float

		ZNPROPERTY(Field = 15)
		uint32_t displayVelocity{ kEffectNoOffset }; // float3(速度方向に伸ばすときだけ)

		/** 見た目: 0 = Sprite。facing: 0 = カメラ正対 / 1 = 速度方向。 */
		ZNPROPERTY(Field = 16)
		uint32_t lookKind{ 0 };

		ZNPROPERTY(Field = 17)
		uint32_t facing{ 0 };

		/** マテリアル(AssetId の Guid。v0 の描画は組み込みのスプライトで、まだ使わない)。 */
		ZNPROPERTY(Field = 18)
		Guid material{};

		/** ソフトフェードの距離(m)。0 = しない。 */
		ZNPROPERTY(Field = 19)
		float softFadeDistance{ 0.25f };
	};

	/** ゲームへ公開する Input 1 つ。値はインスタンスごとの Input 領域の offset に置く(16B スロット)。 */
	ZNSTRUCT(Product)
	struct EffectProductInput final
	{
		/** 名前の FNV-1a 32(C# と同じ)。 */
		ZNPROPERTY(Field = 1)
		uint32_t nameHash{ 0 };

		/** EffectValueType(0 Float … 6 Bool)。 */
		ZNPROPERTY(Field = 2)
		uint32_t type{ 0 };

		ZNPROPERTY(Field = 3)
		uint32_t offset{ 0 };

		ZNPROPERTY(Field = 4)
		float defaultX{ 0.0f };

		ZNPROPERTY(Field = 5)
		float defaultY{ 0.0f };

		ZNPROPERTY(Field = 6)
		float defaultZ{ 0.0f };

		ZNPROPERTY(Field = 7)
		float defaultW{ 0.0f };
	};

	ZNSTRUCT(Product, CsWriter)
	struct EffectProduct final
	{
		ZNPROPERTY(Field = 1)
		ProductSpan<EffectProductPart> parts{};

		ZNPROPERTY(Field = 2)
		ProductSpan<EffectProductInput> inputs{};

		/** Part のパラメータ領域を連結したもの。 */
		ZNPROPERTY(Field = 3)
		ProductSpan<uint8_t> bytes{};

		/** Input 領域のバイト数(インスタンスごと)。 */
		ZNPROPERTY(Field = 4)
		uint32_t inputBlockBytes{ 16 };

		/** 固定 bounds(Effect ローカル・m)。 */
		ZNPROPERTY(Field = 5)
		Vector3f boundsMin{};

		ZNPROPERTY(Field = 6)
		Vector3f boundsMax{};

		/** Channel の本数(0 = 使わない)・1 本 1 フレームの容量・イベントの連鎖の深さの上限(EffectSystem.md §4)。 */
		ZNPROPERTY(Field = 7)
		uint32_t channelCount{ 0 };

		ZNPROPERTY(Field = 8)
		uint32_t channelCapacity{ 0 };

		ZNPROPERTY(Field = 9)
		uint32_t maxGeneration{ 4 };
	};
}
