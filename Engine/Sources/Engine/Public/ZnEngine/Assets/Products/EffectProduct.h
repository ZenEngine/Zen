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

		/** フリップブックのコマ番号(Renderer に SubUV の格子があるときだけ表示 SoA に載る)。 */
		ZNPROPERTY(Field = 16)
		uint32_t displaySubUV{ kEffectNoOffset }; // float(SubUVIndex)

		/**
		* 別 Effect の参照から展開した Part の置き場所(EffectSystem.md §1-1)。直接の Part は salt 0・Input 先頭 0・単位変換。
		* - seedSalt: インスタンスの seed に混ぜる(参照の Id から。同じ参照先を 2 回参照しても乱数がずれる)。
		* - inputBase: この Part が読む Input ブロックの先頭(カーネルは参照先のレイアウトの相対オフセットで読む)。
		* - placement*: 親 Effect ローカルへの変換の列(軸 X / Y / Z = 回転 × スケール、位置)。cook が計算した行列をそのまま運ぶ。
		*   Part の変換 = インスタンスの変換 × Matrix44f::FromColumns(配置)。
		*/
		ZNPROPERTY(Field = 17)
		uint32_t seedSalt{ 0 };

		ZNPROPERTY(Field = 18)
		uint32_t inputBase{ 0 };

		ZNPROPERTY(Field = 19)
		Vector3f placementAxisX{ 1.0f, 0.0f, 0.0f };

		ZNPROPERTY(Field = 20)
		Vector3f placementAxisY{ 0.0f, 1.0f, 0.0f };

		ZNPROPERTY(Field = 21)
		Vector3f placementAxisZ{ 0.0f, 0.0f, 1.0f };

		ZNPROPERTY(Field = 22)
		Vector3f placementPosition{};

		/** Ribbon Renderer の並べ替えが読む保存属性 SoA の先頭(UniqueId は常にある。RibbonId は書く module があるときだけ)。 */
		ZNPROPERTY(Field = 23)
		uint32_t storedUniqueId{ kEffectNoOffset };

		ZNPROPERTY(Field = 24)
		uint32_t storedRibbonId{ kEffectNoOffset };

		/** 粒ごとの照明(Renderer.lit = 1)が書く表示属性 LitColor(float4)。無ければ kEffectNoOffset。 */
		ZNPROPERTY(Field = 25)
		uint32_t displayLitColor{ kEffectNoOffset };
	};

	/**
	* Renderer 1 つ = Part の粒(表示 SoA)を読んで描く方法(EffectSystem.md §3-2)。Part が粒の生成とシミュレーションを持ち、
	* Renderer は読むだけ(同じ Part に何個あっても粒の数・更新処理は増えない)。並び = 描画順(半透明の前後)。
	* 無効な Renderer は cook が落とす。
	*/
	ZNSTRUCT(Product)
	struct EffectProductRenderer final
	{
		/** 読む Part(EffectProduct::parts の番号)。 */
		ZNPROPERTY(Field = 1)
		uint32_t part{ 0 };

		/** 見た目: 0 = Sprite。facing: 0 = カメラ正対 / 1 = 速度方向。 */
		ZNPROPERTY(Field = 2)
		uint32_t kind{ 0 };

		ZNPROPERTY(Field = 3)
		uint32_t facing{ 0 };

		/**
		* マテリアル(AssetId の Guid。無効 = 組み込みの丸いスプライト)。Translucent/Additive のマテリアルの粒用 PS
		* (MaterialProduct::particleShaderChunk)で描く。粒の色はマテリアルグラフの Particle Color ノードで読む。
		*/
		ZNPROPERTY(Field = 4)
		Guid material{};

		/** ソフトフェードの距離(m)。0 = しない。 */
		ZNPROPERTY(Field = 5)
		float softFadeDistance{ 0.25f };

		/** SubUV フリップブックの列数・行数(1×1 = しない)。コマ番号は Part の表示属性 SubUVIndex(displaySubUV)。 */
		ZNPROPERTY(Field = 6)
		uint32_t subUVColumns{ 1 };

		ZNPROPERTY(Field = 7)
		uint32_t subUVRows{ 1 };

		/** 粒のサイズに掛ける倍率(表示属性 Size × これ)。 */
		ZNPROPERTY(Field = 8)
		float sizeScale{ 1.0f };

		/** Mesh Renderer(kind = 1)が置くメッシュ(AssetId の Guid。無効 = 描かない)。facing は向き(0 速度 / 1 ワールド / 2 カメラ)。 */
		ZNPROPERTY(Field = 9)
		Guid mesh{};

		/** Mesh Renderer の indexed draw 引数の枠(Part 内で 0..3。cook が振る。EffectSimulation.slang EFFECT_ARGS_MESH_DRAW)。 */
		ZNPROPERTY(Field = 10)
		uint32_t drawSlot{ 0 };

		/** 照明: 0 = unlit / 1 = 粒ごと(表示属性 LitColor を描く)/ 2 = 画素ごと(粒の色 = 反射率を画素で照らす)。 */
		ZNPROPERTY(Field = 11)
		uint32_t lit{ 0 };

		/** Ribbon Renderer(kind = 2): 帯 1 本あたりのテクスチャの繰り返し数(u)。 */
		ZNPROPERTY(Field = 12)
		float uvTiles{ 1.0f };

		/** 1 = 粒を奥行きで遠い順に描く(アルファブレンドの前後を正す。Sprite / Mesh。Ribbon は帯の順で描くので無関係)。 */
		ZNPROPERTY(Field = 13)
		uint32_t sortByDepth{ 1 };

		/** 水面変位 Renderer(kind = 3): 粒ごとの泡の濃度 φ(× Color.a)。負 = 泡を消す(River.md §11)。 */
		ZNPROPERTY(Field = 14)
		float waterFoam{ 0.0f };
	};

	/** 親の Input の 16B スロットを、参照の Input ブロックへ写す 1 件(EffectSystem.md §1-1)。 */
	ZNSTRUCT(Product)
	struct EffectProductInputCopy final
	{
		ZNPROPERTY(Field = 1)
		uint32_t source{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t destination{ 0 };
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

		/** Input 領域全体(親 + 参照ごとのブロック)の初期内容(inputBlockBytes)。参照の Input の既定値・定数はここにだけある。 */
		ZNPROPERTY(Field = 10)
		ProductSpan<uint8_t> inputInitial{};

		/** 親の Input を書いたら一緒に書く参照の Input スロット(型は cook で同じと確認済み)。 */
		ZNPROPERTY(Field = 11)
		ProductSpan<EffectProductInputCopy> inputCopies{};

		/** 描き方(EffectSystem.md §3-2)。並び = 描画順。参照から展開した Part の Renderer も含む。 */
		ZNPROPERTY(Field = 12)
		ProductSpan<EffectProductRenderer> renderers{};
	};
}
