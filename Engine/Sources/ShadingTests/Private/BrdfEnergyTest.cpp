#include "ShadingTestFixture.h"
#include "../Shaders/Generated/ShadingTestShaders.h"
#include <cstdint>
#include <cmath>
#include <sstream>
#include <vector>

// BRDF のエネルギー検証(ホワイトファーネス)。
//
// 出荷している ZnShaders.Shading.Brdf を GPU 上でそのまま数値積分し、
// 「エネルギーが 1 に戻るか」「roughness に対して単調か」を数値で固定する。
// 絵にせず積分値で見るので、露出・トーンマップ・カラースペースの影響を受けない。
//
// 検出できるもの: NDF の正規化崩れ、可視項の分母のゼロ割・符号ミス、alpha 規約の取り違え、
// エネルギー保存の破れ(1 を超える)、多重散乱補償がエネルギーを戻さなくなる退行。
// 検出できないもの: G-Buffer への符号化やライト単位など、パイプライン結線側の不具合。
// そちらは実シーンを通す別のテストで見る。

namespace zen::test
{
	namespace
	{
		// BrdfEnergy.slang の kMode* と一致。
		enum class BrdfEnergyMode : uint32_t
		{
			NdfNormalization = 0,
			SpecularEnergy = 1,
			DiffuseEnergy = 2,
			CompensatedEnergy = 3,
			IblEnergySplit = 4,
			IblDiffuseWeight = 5,
			GrazingEnergy = 6,
			Boundary = 7,
		};

		// BrdfEnergy.slang の cbuffer Push と一致。
		struct BrdfEnergyPush
		{
			uint32_t uavIndex{ 0 };
			uint32_t mode{ 0 };
			uint32_t thetaSteps{ 0 };
			uint32_t phiSteps{ 0 };
			uint32_t cellCountX{ 0 };
			uint32_t cellCountY{ 0 };
			float roughnessMin{ 0.0f };
			float roughnessMax{ 0.0f };
			float novMin{ 0.0f };
			float novMax{ 0.0f };
			float f0{ 0.0f };
		};

		constexpr uint32_t kRoughnessCells{ 8 };
		constexpr uint32_t kNovCells{ 4 };
		constexpr uint32_t kThetaSteps{ 256 };
		constexpr uint32_t kPhiSteps{ 256 };

		// roughness の下限は D_GGX の k クランプ(453.5)が効き始める手前に置く。
		// alpha = roughness² が 1/453.5 を下回るとクランプでエネルギーが落ちるのは仕様どおりの挙動で、
		// ここで測りたい「正規化が正しいか」とは別の話になるため範囲から外す。
		constexpr float kRoughnessMin{ 0.05f };
		constexpr float kRoughnessMax{ 1.0f };
		constexpr float kNovMin{ 0.1f };
		constexpr float kNovMax{ 1.0f };

		[[nodiscard]] float CellRoughness(uint32_t x)
		{
			const float t{ (static_cast<float>(x) + 0.5f) / static_cast<float>(kRoughnessCells) };
			return kRoughnessMin + (kRoughnessMax - kRoughnessMin) * t;
		}

		[[nodiscard]] float CellNov(uint32_t y)
		{
			const float t{ (static_cast<float>(y) + 0.5f) / static_cast<float>(kNovCells) };
			return kNovMin + (kNovMax - kNovMin) * t;
		}

		[[nodiscard]] BrdfEnergyPush MakePush(BrdfEnergyMode mode)
		{
			BrdfEnergyPush push{};
			push.mode = static_cast<uint32_t>(mode);
			push.thetaSteps = kThetaSteps;
			push.phiSteps = kPhiSteps;
			push.cellCountX = kRoughnessCells;
			push.cellCountY = kNovCells;
			push.roughnessMin = kRoughnessMin;
			push.roughnessMax = kRoughnessMax;
			push.novMin = kNovMin;
			push.novMax = kNovMax;
			push.f0 = 1.0f;
			return push;
		}

		/**
		* 鏡面ホワイトファーネスの実測ベースライン(F = 1)。添字は values と同じ NoV 主順。
		*
		* この表が測るのは D·V の **単散乱ローブだけ** で、多重散乱補償は掛かっていない。
		* 補償は乗数として単散乱ローブの外に掛かる設計(SpecularEnergyCompensation)なので、
		* 補償を入れてもこの表は変わらないのが正しい。補償後に 1.0 へ戻ることは
		* SpecularEnergyCompensationRestoresEnergy が別に確かめている。
		* ここの役目は単散乱ローブ自体が変わっていないことの固定。
		*
		* 値は解析的な求積なので機種差はほぼ出ないが、浮動小数の丸め差を吸収する許容を持たせる。
		*/
		constexpr float kSpecularEnergyBaseline[kRoughnessCells * kNovCells]
		{
			// NoV = 0.2125
			0.956449f, 0.833363f, 0.730871f, 0.701514f, 0.699666f, 0.698169f, 0.682016f, 0.650534f,
			// NoV = 0.4375
			0.984416f, 0.931855f, 0.847368f, 0.758386f, 0.690936f, 0.634863f, 0.577393f, 0.513530f,
			// NoV = 0.6625
			0.993911f, 0.970141f, 0.917091f, 0.834755f, 0.734768f, 0.632044f, 0.531632f, 0.435737f,
			// NoV = 0.8875
			0.998471f, 0.989919f, 0.960987f, 0.895768f, 0.788111f, 0.652416f, 0.512002f, 0.385314f,
		};
		constexpr float kSpecularEnergyTolerance{ 0.01f };

		// 失敗時に何が起きたか読めるよう、表を丸ごとテスト出力へ流す。
		void LogTable(const char* title, const std::vector<float>& values)
		{
			std::ostringstream out{};
			out << title << "\n";
			out << "  roughness \\ NoV";
			for (uint32_t y{ 0 }; y < kNovCells; ++y)
			{
				out << "    " << CellNov(y);
			}
			out << "\n";
			for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
			{
				out << "  " << CellRoughness(x) << "          ";
				for (uint32_t y{ 0 }; y < kNovCells; ++y)
				{
					out << "  " << values[y * kRoughnessCells + x];
				}
				out << "\n";
			}
			std::cout << out.str();
		}
	}

	// 浅い視線と出荷粗さ下限の組み合わせを、独立した端点ケースとして検証する。
	TEST_F(ShadingTest, GrazingEnergyIsFiniteBoundedAndConverged)
	{
		// cos(85/89/89.9 度)と、出荷側で使う NoV の下限。端点を中央サンプルで取り逃がさない。
		constexpr float viewCosines[]{ 0.087155743f, 0.017452406f, 0.001745328f, 0.0001f };
		constexpr float roughnesses[]{ 0.045f, 0.05f, 0.2f, 1.0f };
		for (const float roughness : roughnesses)
		{
			for (const float nov : viewCosines)
			{
				SCOPED_TRACE(::testing::Message() << "roughness=" << roughness << " NoV=" << nov);
				BrdfEnergyPush push{ MakePush(BrdfEnergyMode::GrazingEnergy) };
				push.cellCountX = push.cellCountY = 1;
				push.roughnessMin = push.roughnessMax = roughness;
				push.novMin = push.novMax = nov;
				float previous{ 0.0f };
				for (const uint32_t steps : { 256u, 512u })
				{
					push.thetaSteps = push.phiSteps = steps;
					const auto values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy), push, 1, 1, 1) };
					ASSERT_EQ(values.size(), 1u);
					const float energy{ values[0] };
					std::cout << "grazing roughness=" << roughness << " NoV=" << nov << " steps=" << steps << " energy=" << energy << '\n';
					ASSERT_TRUE(std::isfinite(energy));
					EXPECT_GT(energy, 0.25f);
					EXPECT_LE(energy, 1.02f); // 既存の単散乱テストと同じエネルギー上限。
					if (steps == 512u) EXPECT_NEAR(energy, previous, 0.005f);
					previous = energy;
				}
			}
		}
	}

	TEST_F(ShadingTest, BrdfBoundaryValuesAreFinite)
	{
		// 積分とは分離し、鏡面頂点 NoH=1、視線/光線が接する NoV=NoL=0 も直接呼ぶ。
		for (const float roughness : { 0.0f, 0.045f, 0.05f, 1.0f })
		{
			for (const float nov : { 0.0f, 0.0001f, 1.0f })
			{
				BrdfEnergyPush push{ MakePush(BrdfEnergyMode::Boundary) };
				push.cellCountX = 3;
				push.cellCountY = 1;
				push.roughnessMin = push.roughnessMax = roughness;
				push.novMin = push.novMax = nov;
				const auto values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy), push, 3, 1, 3) };
				ASSERT_EQ(values.size(), 3u);
				for (uint32_t i{ 0 }; i < 3; ++i)
				{
					SCOPED_TRACE(::testing::Message() << "roughness=" << roughness << " NoV=" << nov << " component=" << i);
					EXPECT_TRUE(std::isfinite(values[i]));
					EXPECT_GE(values[i], 0.0f);
				}
			}
		}
	}

	/**
	* NDF の正規化: ∫ D(h)·cosθh dωh = 1。
	* 解析形の GGX pdf で重点サンプリングしているので、D が正しければ全サンプルで比が 1 になり
	* 求積誤差はほぼ入らない。落ちたら D_GGX の式そのものが壊れている。
	*/
	TEST_F(ShadingTest, NdfIsNormalized)
	{
		BrdfEnergyPush push{ MakePush(BrdfEnergyMode::NdfNormalization) };
		const std::vector<float> values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
			push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells) };

		LogTable("NDF normalization (expected 1.0)", values);

		for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
		{
			for (uint32_t y{ 0 }; y < kNovCells; ++y)
			{
				EXPECT_NEAR(values[y * kRoughnessCells + x], 1.0f, 1.0e-3f)
					<< "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
			}
		}
	}

	/**
	* 拡散のエネルギー: ∫ (1/π)·cosθ dω = 1。
	* 同時に求積の足場そのものの自己検査になる。ここが 1 にならなければ、
	* 疑うべきは BRDF ではなくテスト側の求積。
	*/
	TEST_F(ShadingTest, DiffuseEnergyIsUnity)
	{
		BrdfEnergyPush push{ MakePush(BrdfEnergyMode::DiffuseEnergy) };
		const std::vector<float> values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
			push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells) };

		LogTable("Diffuse energy (expected 1.0)", values);

		for (const float value : values)
		{
			EXPECT_NEAR(value, 1.0f, 1.0e-3f);
		}
	}

	/**
	* 鏡面のホワイトファーネス: 一様輝度 1・F = 1 のもとで ∫ D·V·NoL dωl。
	*
	* 単散乱ローブだけを測るので 1 を下回るのが正しい(失われる分は多重散乱補償が別に戻す)。
	* 役目はバグ検出ではなく **単散乱ローブの固定**。
	* 1 を超える・roughness に対して増える・極端に小さいといった挙動は式の破綻なので落とす。
	*/
	TEST_F(ShadingTest, SpecularEnergyIsBoundedAndDecreasing)
	{
		BrdfEnergyPush push{ MakePush(BrdfEnergyMode::SpecularEnergy) };
		const std::vector<float> values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
			push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells) };

		LogTable("Specular white furnace, F=1 (expected <= 1.0)", values);

		for (uint32_t y{ 0 }; y < kNovCells; ++y)
		{
			for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
			{
				const uint32_t index{ y * kRoughnessCells + x };
				const float value{ values[index] };
				// エネルギー保存: 入射より多く返してはいけない。可視項は近似なので僅かな超過だけ許す。
				EXPECT_LE(value, 1.02f) << "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
				// 破滅的な欠損(分母のゼロ割・符号ミス・alpha 規約の取り違え)を弾く下限。
				EXPECT_GT(value, 0.25f) << "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
				// 既知の単散乱欠損の固定。ずれたら BRDF が変わったということ。
				EXPECT_NEAR(value, kSpecularEnergyBaseline[index], kSpecularEnergyTolerance)
					<< "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
			}

			// roughness を上げるほど単散乱の取りこぼしは増える。増加へ転じたら式が壊れている。
			for (uint32_t x{ 1 }; x < kRoughnessCells; ++x)
			{
				const float previous{ values[y * kRoughnessCells + x - 1] };
				const float current{ values[y * kRoughnessCells + x] };
				EXPECT_LE(current, previous + 0.01f)
					<< "NoV=" << CellNov(y) << " roughness " << CellRoughness(x - 1)
					<< " -> " << CellRoughness(x) << " でエネルギーが増えている";
			}
		}
	}

	/**
	* 多重散乱補償(Brdf.slang SpecularEnergyCompensation)がエネルギーを戻すこと。
	*
	* f0 = 1 では Schlick の F が恒等的に 1 になるので、補償後のエネルギーは定義上ちょうど 1 へ戻る。
	* ここが 1 にならなければ補償の式・クランプ・方向アルベドの取り方のどれかが壊れている。
	* 出典は Kulla & Conty 2017(Imageworks)と Turquin 2019(Unity)。Brdf.slang の該当箇所に併記。
	*/
	TEST_F(ShadingTest, SpecularEnergyCompensationRestoresEnergy)
	{
		BrdfEnergyPush push{ MakePush(BrdfEnergyMode::CompensatedEnergy) };
		push.f0 = 1.0f;
		const std::vector<float> values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
			push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells) };

		LogTable("Compensated specular energy, f0=1 (expected 1.0)", values);

		for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
		{
			for (uint32_t y{ 0 }; y < kNovCells; ++y)
			{
				EXPECT_NEAR(values[y * kRoughnessCells + x], 1.0f, 1.0e-3f)
					<< "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
			}
		}
	}

	/**
	* 誘電体(f0 = 0.04)では補償はほとんど効かない。
	* 金属だけが明るくなり、非金属の見た目は実質変わらないことを数値で押さえておく。
	*/
	TEST_F(ShadingTest, SpecularEnergyCompensationIsNegligibleForDielectrics)
	{
		BrdfEnergyPush push{ MakePush(BrdfEnergyMode::CompensatedEnergy) };
		push.f0 = 0.04f;
		const std::vector<float> compensated{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
			push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells) };

		LogTable("Compensated specular energy, f0=0.04", compensated);

		// 誘電体の鏡面反射率そのものが小さいので、補償後も総エネルギーは 1 を大きく下回る。
		for (const float value : compensated)
		{
			EXPECT_LT(value, 0.35f);
			EXPECT_GT(value, 0.0f);
		}
	}

	/**
	* IBL のエネルギー分割(Brdf.slang ComputeIblEnergySplit / Fdez-Agüera 2019)が閉じていること。
	*
	* 放射輝度 = 放射照度 = 1、アルベド = 1 の環境に置いた面の反射エネルギーは
	*   FssEss(鏡面単一散乱) + FmsEms(鏡面多重散乱) + kD(拡散へ渡る残り)
	* で、これが 1 を超えたら入射より多くを返している。従来の split-sum は鏡面分を拡散から
	* 引いていなかったため、grazing でここが 1 を超えていた(輪郭が白く浮く原因)。
	*
	* 上限だけでなく下限も見る。エネルギーを落としすぎる実装(単純に 1 - F を掛けるだけの近似など)は
	* 粗い金属で目に見えて暗くなるので、そちらへの退行も同時に止める。
	* LUT は出荷の IntegrateEnvBrdf をその場で積むので、LUT 生成側の退行もここに出る。
	*/
	TEST_F(ShadingTest, IblEnergySplitIsConserving)
	{
		for (const float f0 : { 0.04f, 0.5f, 1.0f })
		{
			BrdfEnergyPush push{ MakePush(BrdfEnergyMode::IblEnergySplit) };
			push.f0 = f0;
			// このモードは閉形式なので thetaSteps を LUT 積分のサンプル数として使う。
			push.thetaSteps = 1024;
			push.phiSteps = 1;
			const std::vector<float> values{ DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
				push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells) };

			std::ostringstream label;
			label << "IBL energy split total, f0=" << f0 << " (expected <= 1.0)";
			LogTable(label.str().c_str(), values);

			for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
			{
				for (uint32_t y{ 0 }; y < kNovCells; ++y)
				{
					const float total{ values[y * kRoughnessCells + x] };
					EXPECT_LE(total, 1.0f + 1.0e-3f)
						<< "f0=" << f0 << " roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
					EXPECT_GT(total, 0.9f)
						<< "f0=" << f0 << " roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
				}
			}
		}
	}

	/**
	* 拡散へ渡る割合 kD が、鏡面の取り分だけ実際に減っていること。
	*
	* IblEnergySplitIsConserving は kD を「残り」として定義しているぶん合計が 1 になるのは構成上ほぼ自明で、
	* クランプが効き始めていないことしか言えない。直したかった挙動そのもの、つまり
	*   ・鏡面が強いほど拡散が減る(f0 が大きいほど kD が小さい)
	*   ・grazing では Fresnel が 1 へ近づき拡散がほぼ消える
	* をここで固定する。従来の実装は kD を持たず常に 1 相当だったので、退行すればここが落ちる。
	*/
	TEST_F(ShadingTest, IblDiffuseWeightFallsWithSpecularTakeoff)
	{
		const auto measure = [this](float f0)
		{
			BrdfEnergyPush push{ MakePush(BrdfEnergyMode::IblDiffuseWeight) };
			push.f0 = f0;
			push.thetaSteps = 1024;
			push.phiSteps = 1;
			return DispatchAndReadFloats(AsBytes(shaders::g_CsBrdfEnergy),
				push, kRoughnessCells, kNovCells, kRoughnessCells * kNovCells);
		};

		const std::vector<float> dielectric{ measure(0.04f) };
		const std::vector<float> metal{ measure(1.0f) };
		LogTable("IBL diffuse weight kD, f0=0.04", dielectric);
		LogTable("IBL diffuse weight kD, f0=1.0", metal);

		for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
		{
			for (uint32_t y{ 0 }; y < kNovCells; ++y)
			{
				const uint32_t index{ y * kRoughnessCells + x };
				// 鏡面が強いほど拡散は減る(等号は許さない = 分割が効いている証拠)。
				EXPECT_LT(metal[index], dielectric[index])
					<< "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
				// 誘電体でも 1 を割る。従来の「拡散素通し」なら 1 のままだった。
				EXPECT_LT(dielectric[index], 1.0f)
					<< "roughness=" << CellRoughness(x) << " NoV=" << CellNov(y);
				EXPECT_GT(dielectric[index], 0.5f);
			}
		}

		// 完全鏡面(f0 = 1)は入射を全部跳ね返すので拡散は残らない。
		for (const float value : metal)
		{
			EXPECT_NEAR(value, 0.0f, 1.0e-3f);
		}

		// 誘電体の grazing: 最も浅い NoV の列が、最も正面の列より暗い(Fresnel の立ち上がり)。
		for (uint32_t x{ 0 }; x < kRoughnessCells; ++x)
		{
			EXPECT_LT(dielectric[0 * kRoughnessCells + x], dielectric[(kNovCells - 1) * kRoughnessCells + x])
				<< "roughness=" << CellRoughness(x);
		}
	}
}
