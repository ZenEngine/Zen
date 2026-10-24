#include "Post/AutoExposurePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderer/LightUnits.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 自動露出の**数値**検証。パスが落ちないことではなく「測光した輝度が middleGray へ着地するか」、
// 「状態が既知の値から始まるか」を見る。ここが無かったせいで、基準が 0.104(≒0.79 EV 暗い)・
// 黒判定の固定閾値・測光寸法の食い違い・パーセンタイルの偏りが長く残った(2026-09)。
// 他のレンダラテストは r.AutoExposure 0 で走るのでこの経路を通らない。
namespace zen::test
{
	namespace
	{
		// 初期化マーカー。ExposureState.slang の kAutoExposureMagic と一致させること。
		constexpr uint32_t kExposureMagic{ 0xA1B2C3D4u };

		/** float → half(最近接丸め・非正規化数対応)。実描画形式 RGBA16F の入力を作るため。 */
		[[nodiscard]] uint16_t FloatToHalf(const float value)
		{
			uint32_t bits{};
			std::memcpy(&bits, &value, sizeof(bits));
			const uint32_t sign{ (bits >> 16) & 0x8000u };
			const int32_t exponent{ static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 };
			const uint32_t mantissa{ bits & 0x7FFFFFu };
			if (exponent >= 16) { return static_cast<uint16_t>(sign | 0x7BFFu); } // 有限最大へ飽和
			if (exponent >= -14)
			{
				const uint32_t half{ (static_cast<uint32_t>(exponent + 15) << 10) | (mantissa >> 13) };
				const uint32_t round{ ((mantissa & 0x1FFFu) > 0x1000u) ? 1u : 0u };
				return static_cast<uint16_t>(sign | (half + round));
			}
			if (exponent < -25) { return static_cast<uint16_t>(sign); }
			// 非正規化数: 2^-24 刻みへ最近接丸め。
			const uint32_t full{ mantissa | 0x800000u };
			const int32_t shift{ -exponent - 1 };
			const uint32_t denorm{ (full + (1u << (shift - 1))) >> shift };
			return static_cast<uint16_t>(sign | (denorm >> 13));
		}

		// 露出状態バッファ(12B raw)のレイアウト。AutoExposure.slang の ExposureState と対。
		struct ExposureStateReadback final
		{
			float exposure;
			float ev100;
			uint32_t magic;
		};

		// ヒストグラムは計測レンジを 63 ビンへ量子化するので、一様入力でも最大で半ビンぶんずれる。
		[[nodiscard]] float HalfBinEv(const ExposureParams& settings)
		{
			return settings.logLuminanceRange / 63.0f * 0.5f;
		}

		class AutoExposureTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_viewState.reset(); // 露出バッファを持っているのでデバイスより先に畳む
				_pass.reset();
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/**
			* 一様な灰色(R=G=B=luminance なので Rec.709 の測光輝度も同じ値)の HDR テクスチャ。
			* regionLuminance を渡すと一部だけその値にする(halfSplit なら左半分、既定は左上 1/4)。
			* 既定は RGBA32F: シェーダは Texture2D<float4> で形式に依存せず、半精度の非正規化数を
			* 避けて期待値を厳密に置ける。実描画形式そのものを見たいときだけ RGBA16F を渡す。
			*/
			[[nodiscard]] rhi::TextureHandle CreateHdr(const char8_t* name, uint32_t width, uint32_t height,
				float luminance, float regionLuminance = -1.0f, bool halfSplit = false,
				rhi::TextureFormat format = rhi::TextureFormat::R32G32B32A32_Float)
			{
				const bool isHalf{ format == rhi::TextureFormat::R16G16B16A16_Float };
				const uint32_t bytesPerPixel{ isHalf ? 8u : 16u };
				std::vector<float> data(static_cast<size_t>(width) * height * 4);
				for (uint32_t y{ 0 }; y < height; ++y)
				{
					for (uint32_t x{ 0 }; x < width; ++x)
					{
						const bool inRegion{ regionLuminance >= 0.0f && x < width / 2
							&& (halfSplit || y < height / 2) };
						const float v{ inRegion ? regionLuminance : luminance };
						float* px{ &data[(static_cast<size_t>(y) * width + x) * 4] };
						px[0] = px[1] = px[2] = v;
						px[3] = 1.0f;
					}
				}
				std::vector<uint16_t> halfData;
				if (isHalf)
				{
					halfData.resize(data.size());
					for (size_t i{ 0 }; i < data.size(); ++i) { halfData[i] = FloatToHalf(data[i]); }
				}

				rhi::TextureCreateDesc desc{};
				desc.width = width;
				desc.height = height;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"AutoExposureTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < height; ++y)
				{
					const void* row{ isHalf
						? static_cast<const void*>(halfData.data() + static_cast<size_t>(y) * width * 4)
						: static_cast<const void*>(data.data() + static_cast<size_t>(y) * width * 4) };
					std::memcpy(mapped + y * layout.rowPitchInBytes, row,
						static_cast<size_t>(width) * bytesPerPixel);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return texture;
			}

			// ---- セッション: 露出状態を跨いで複数フレーム回す(view 1 つぶんの寿命)。 ----

			/** view を作り直す(= 新しい viewport / 新しい露出状態)。 */
			void BeginSession()
			{
				_viewState.reset();
				_pass = std::make_unique<AutoExposurePass>(*_device, *_shaders, *_psoCache);
				_viewState = std::make_unique<ViewportHistory>(*_device);
				_viewTimeSeconds = 10.0; // 渡す時刻(適応の経過時間 = この差。0 始まりでなくてよい)
			}

			/**
			* frames 回ぶん自動露出を積んで実行する。各フレームの前に渡す時刻を dtSeconds 進める
			* (適応の経過時間は時刻の差 = テストが時間を決める。描画では ExposureNode が実時間を渡す)。
			*/
			void RunFrames(rhi::TextureHandle sceneColor, const ExposureParams& settings, uint32_t frames = 3,
				double dtSeconds = 1.0 / 60.0)
			{
				for (uint32_t frame{ 0 }; frame < frames; ++frame)
				{
					_viewTimeSeconds += dtSeconds;
					_device->BeginFrame();
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle imported{ graph.ImportTexture(u8"AutoExposureTestColor", sceneColor,
						_device->GetTextureDesc(sceneColor),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					const RGBufferHandle state{ _pass->AddPasses(graph, imported, _viewState->autoExposure, settings, _viewTimeSeconds) };
					EXPECT_TRUE(state.IsValid());
					graph.Compile();
					_device->WaitCpu(graph.Execute());
					_device->EndFrame();
				}
			}

			/** カメラカット相当(履歴世代の変化)。実運用と同じ入口を通す。 */
			void RequestCut(uint32_t epoch) { _viewState->ResetAutoExposureIfEpochChanged(epoch); }

			[[nodiscard]] ExposureStateReadback ReadState()
			{
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = sizeof(ExposureStateReadback),
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"AutoExposureTestReadback" }) };
				_buffers.push_back(readback);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(readback, 0, _viewState->autoExposure.exposure, 0, sizeof(ExposureStateReadback));
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));

				ExposureStateReadback result{};
				std::memcpy(&result, _device->GetMappedAddress(readback), sizeof(result));
				return result;
			}

			/** 新しい view で数フレーム回して確定した露出状態を返す(使い切りの近道)。 */
			[[nodiscard]] ExposureStateReadback Run(rhi::TextureHandle sceneColor, const ExposureParams& settings)
			{
				BeginSession();
				RunFrames(sceneColor, settings);
				return ReadState();
			}

			/** 時間適応を 1 フレームで畳む設定(数値の答えだけを見る)。 */
			[[nodiscard]] static ExposureParams ImmediateSettings()
			{
				ExposureParams settings{};
				settings.speedUp = 1000.0f;
				settings.speedDown = 1000.0f;
				return settings;
			}

			/** ほとんど動かない適応(1 フレームでは目標へ届かない)。スナップとの差を見るため。 */
			[[nodiscard]] static ExposureParams SluggishSettings()
			{
				ExposureParams settings{};
				settings.speedUp = 0.01f;
				settings.speedDown = 0.01f;
				return settings;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<AutoExposurePass> _pass{};
			std::unique_ptr<ViewportHistory> _viewState{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
			double _viewTimeSeconds{ 10.0 };
		};
	}

	// ---- 基準: 測光した輝度は middleGray(0.18)へ着地する。 ----
	// 写真式の exposure = 1/(1.2·2^EV100) は 0.104 へ写す = 0.79 EV 暗く、半ビン許容では通らない。
	TEST_F(AutoExposureTest, UniformLuminanceLandsOnMiddleGray)
	{
		constexpr float kLuminance{ 0.1f }; // 計測空間。EV100 も適応レンジも中央付近に入る値
		const ExposureParams settings{ ImmediateSettings() };
		const rhi::TextureHandle color{ CreateHdr(u8"AutoExposureUniform", 128, 128, kLuminance) };

		const ExposureStateReadback state{ Run(color, settings) };
		ASSERT_EQ(state.magic, kExposureMagic) << "露出が確定していない(縮約が書いていない)";

		const float landedAt{ state.exposure * kLuminance };
		EXPECT_NEAR(std::log2(landedAt / kMiddleGray), 0.0f, HalfBinEv(settings))
			<< "着地値 " << landedAt << "(期待 " << kMiddleGray << ")";
	}

	// ---- 実描画の形式(RGBA16F)でも測光が成立する。 ----
	// 常に RGBA32F で試すと、保存精度に起因する問題を丸ごと見逃す。
	TEST_F(AutoExposureTest, MetersInTheRealSceneColorFormat)
	{
		constexpr float kLuminance{ 0.1f }; // half の正規化数域。丸め誤差は無視できる
		const ExposureParams settings{ ImmediateSettings() };
		const rhi::TextureHandle color{ CreateHdr(u8"AutoExposureHalf", 128, 128, kLuminance,
			-1.0f, false, rhi::TextureFormat::R16G16B16A16_Float) };

		const ExposureStateReadback state{ Run(color, settings) };
		ASSERT_EQ(state.magic, kExposureMagic);

		const float landedAt{ state.exposure * kLuminance };
		EXPECT_NEAR(std::log2(landedAt / kMiddleGray), 0.0f, HalfBinEv(settings))
			<< "着地値 " << landedAt << "(期待 " << kMiddleGray << ")";
	}

	// ---- 計測の下端は minLogLuminance だけが決める。 ----
	// 旧実装は 1e-6 固定の黒判定を別に持っており、この輝度は「黒」として全画素が捨てられ、
	// 縮約が早期 return して露出が一度も書かれなかった。
	// 既定値ではなく「この設定が下端を決める」ことを見たいので、レンジは明示する。
	TEST_F(AutoExposureTest, DarkSceneInsideConfiguredRangeIsMetered)
	{
		constexpr float kLuminance{ 1e-7f }; // 旧固定閾値(1e-6)より暗い
		ExposureParams settings{ ImmediateSettings() };
		settings.minLogLuminance = -14.0f; // 既定(実効下限 -5)ではなく設定が効くことを見る
		const float rangeFloor{ settings.minLogLuminance + std::log2(kLightPreExposure) };
		ASSERT_GT(std::log2(kLuminance), rangeFloor) << "テスト条件: 設定した計測レンジの内側であること";
		ASSERT_LT(std::log2(kLuminance), rangeFloor + settings.logLuminanceRange);

		const rhi::TextureHandle color{ CreateHdr(u8"AutoExposureDark", 128, 128, kLuminance) };
		const ExposureStateReadback state{ Run(color, settings) };
		ASSERT_EQ(state.magic, kExposureMagic) << "暗いシーンで露出が確定していない(全画素が黒として捨てられた)";

		const float landedAt{ state.exposure * kLuminance };
		EXPECT_NEAR(std::log2(landedAt / kMiddleGray), 0.0f, HalfBinEv(settings))
			<< "着地値 " << landedAt << "(期待 " << kMiddleGray << ")";
	}

	// ---- 測光は入力テクスチャ全体を見る(左上の一部だけではない)。 ----
	// 呼び手の持つ寸法を渡していた頃は、アップスケール時に出力解像度のテクスチャへ内部解像度の
	// 寸法が渡り、左上 1/4 しか測らなかった。
	TEST_F(AutoExposureTest, MeteringCoversWholeTextureNotJustTopLeft)
	{
		constexpr float kBright{ 0.1f };
		constexpr float kDark{ 0.01f };
		const ExposureParams settings{ ImmediateSettings() };

		const rhi::TextureHandle uniform{ CreateHdr(u8"AutoExposureAllBright", 128, 128, kBright) };
		const rhi::TextureHandle mixed{ CreateHdr(u8"AutoExposureQuadrant", 128, 128, kDark, kBright) };

		const ExposureStateReadback uniformState{ Run(uniform, settings) };
		const ExposureStateReadback mixedState{ Run(mixed, settings) };
		ASSERT_EQ(uniformState.magic, kExposureMagic);
		ASSERT_EQ(mixedState.magic, kExposureMagic);

		EXPECT_GT(mixedState.exposure, uniformState.exposure * 1.05f)
			<< "左上 1/4 だけ明るい画像が全面明るい画像と同じ露出 = 左上しか測っていない";
	}

	// ---- 刈り込みの帯は中央値をまたいで対称(既定)。 ----
	// 明暗ちょうど半々の画像は、測光結果が 2 つの輝度の(log の)中点に来る。
	// 旧既定の [0.45, 0.95] は帯の中心が約 70 パーセンタイルにあり、明るい側へ 9:1 で偏っていた。
	TEST_F(AutoExposureTest, SymmetricBimodalSceneMetersAtTheMidpoint)
	{
		constexpr float kDark{ 0.01f };
		constexpr float kBright{ 1.0f };
		// log の中点 = 2 つの幾何平均。ここへ着地するなら帯は中央値について対称。
		const float midpoint{ std::sqrt(kDark * kBright) };
		const ExposureParams settings{ ImmediateSettings() };

		const rhi::TextureHandle color{ CreateHdr(u8"AutoExposureBimodal", 128, 128,
			kBright, kDark, /*halfSplit*/ true) };
		const ExposureStateReadback state{ Run(color, settings) };
		ASSERT_EQ(state.magic, kExposureMagic);

		const float meteredLuminance{ kMiddleGray / state.exposure };
		EXPECT_NEAR(std::log2(meteredLuminance / midpoint), 0.0f, HalfBinEv(settings))
			<< "測光輝度 " << meteredLuminance << "(期待 " << midpoint << ")";
	}

	// ---- 初回が全黒なら露出は「未確定」のまま。 ----
	// 状態バッファは NOT_ZEROED プールから来るので、生成時にゼロクリアしていないと
	// 前の露出バッファの残骸(有効な magic + 別シーンの露出)を読み戻し得た。
	// 全黒は縮約が早期 return する経路なので、初期化が効いていないと発覚しにくい。
	TEST_F(AutoExposureTest, AllBlackFirstFrameLeavesExposureUnresolved)
	{
		const rhi::TextureHandle black{ CreateHdr(u8"AutoExposureBlack", 128, 128, 0.0f) };
		const ExposureStateReadback state{ Run(black, ImmediateSettings()) };

		EXPECT_NE(state.magic, kExposureMagic)
			<< "全黒なのに露出が確定している(未初期化メモリを初期化済みと誤認)。exposure="
			<< state.exposure;
	}

	// ---- カメラカット後は前シーンの露出から適応せず、目標へスナップする。 ----
	// リセットはバッファを壊さずフラグで伝える。壊して作り直すと、解放直後の 12B が
	// 次の確保で再利用されやすく、捨てたい状態をそのまま読み戻す確率が最大化する。
	TEST_F(AutoExposureTest, EpochResetSnapsInsteadOfAdaptingFromPreviousScene)
	{
		constexpr float kBright{ 1.0f };
		constexpr float kDark{ 0.01f };
		const rhi::TextureHandle bright{ CreateHdr(u8"AutoExposureCutBright", 128, 128, kBright) };
		const rhi::TextureHandle dark{ CreateHdr(u8"AutoExposureCutDark", 128, 128, kDark) };
		const ExposureParams sluggish{ SluggishSettings() };

		// 明るいシーンで収束 → カット → 暗いシーンを 1 フレーム。
		BeginSession();
		RunFrames(bright, ImmediateSettings());
		const float brightExposure{ ReadState().exposure };
		RequestCut(/*epoch*/ 7);
		RunFrames(dark, sluggish, /*frames*/ 1);
		const ExposureStateReadback afterCut{ ReadState() };

		// 対照: カット無しで同じ 1 フレーム。遅い適応なので明るいシーンの露出のままのはず。
		BeginSession();
		RunFrames(bright, ImmediateSettings());
		RunFrames(dark, sluggish, /*frames*/ 1);
		const ExposureStateReadback withoutCut{ ReadState() };

		ASSERT_EQ(afterCut.magic, kExposureMagic);
		ASSERT_EQ(withoutCut.magic, kExposureMagic);
		EXPECT_NEAR(withoutCut.exposure, brightExposure, brightExposure * 0.05f)
			<< "テスト条件: カット無しなら 1 フレームではほとんど動かない";

		const float landedAt{ afterCut.exposure * kDark };
		EXPECT_NEAR(std::log2(landedAt / kMiddleGray), 0.0f, HalfBinEv(sluggish))
			<< "カット後にスナップしていない(前シーンの露出から適応している)";
	}

	// ---- 露出補正は EV クランプに張り付いても効く。 ----
	// 補正をクランプの内側で引いていた頃は、上下限に達すると補正が飲み込まれていた。
	TEST_F(AutoExposureTest, ExposureCompensationAppliesEvenAtTheClampRail)
	{
		const rhi::TextureHandle color{ CreateHdr(u8"AutoExposureRail", 128, 128, 0.1f) };
		ExposureParams pinned{ ImmediateSettings() };
		pinned.minEv100 = 0.0f; // 上下限を一致させて適応 EV を固定する
		pinned.maxEv100 = 0.0f;

		const ExposureStateReadback base{ Run(color, pinned) };
		pinned.compensationEV = 1.0f;
		const ExposureStateReadback biased{ Run(color, pinned) };
		ASSERT_EQ(base.magic, kExposureMagic);
		ASSERT_EQ(biased.magic, kExposureMagic);

		EXPECT_NEAR(biased.exposure / base.exposure, 2.0f, 0.01f)
			<< "+1 EV の補正が 2 倍になっていない(クランプに飲まれている)";
		EXPECT_NEAR(biased.ev100, base.ev100, 1e-4f) << "保存する EV は補正を含まないシーン EV";
	}

	// ======================================================================
	// 時間適応(明順応・暗順応)。経過時間 = 渡した時刻の差(テストが決める。描画では実時間)。期待値は指数追従の解析解:
	//   EV(T) = 目標 + (開始 − 目標) · exp(−速さ · T)
	// 開始と目標は「その画面へスナップした EV」を実測して使う(ヒストグラムの量子化に依存しない)。
	// ======================================================================

	namespace
	{
		constexpr float kBrightLuminance{ 0.1f };          // 計測空間(レンジの中ほど)
		constexpr float kDarkLuminance{ 0.1f / 16.0f };    // 4 EV 暗い
	}

	// ---- フレームレートに依らない: 同じ経過時間なら 30fps でも 120fps でも同じ露出(解析解とも一致)。 ----
	// 1 フレームの進み方を dt で積むので、式が「1 − exp(−速さ·dt)」でなく速さ·dt の線形近似などだと fps で結果が変わる。
	TEST_F(AutoExposureTest, AdaptationIsFrameRateIndependent)
	{
		ExposureParams settings{};
		settings.speedUp = 3.0f;
		settings.speedDown = 1.0f;
		const rhi::TextureHandle dark{ CreateHdr(u8"AutoExposureAdaptDark", 64, 64, kDarkLuminance) };
		const rhi::TextureHandle bright{ CreateHdr(u8"AutoExposureAdaptBright", 64, 64, kBrightLuminance) };
		const float darkEv{ Run(dark, ImmediateSettings()).ev100 };
		const float brightEv{ Run(bright, ImmediateSettings()).ev100 };
		ASSERT_GT(brightEv - darkEv, 3.5f) << "前提: 明暗の差が 4 EV 近くある";

		constexpr double kDuration{ 0.5 };
		const double rates[]{ 30.0, 60.0, 120.0, 144.0 };
		const float expected{ brightEv + (darkEv - brightEv) * std::exp(-settings.speedUp * static_cast<float>(kDuration)) };
		for (const double fps : rates)
		{
			BeginSession();
			RunFrames(dark, settings, 1); // 初回はスナップ(暗い画面に慣れた状態から始める)
			const uint32_t frames{ static_cast<uint32_t>(std::lround(kDuration * fps)) };
			RunFrames(bright, settings, frames, 1.0 / fps);
			const float ev{ ReadState().ev100 };
			std::printf("[exposure fps] %5.1f fps × %u フレーム(%.2f 秒): EV %.3f(解析解 %.3f)\n", fps, frames, kDuration, ev, expected);
			EXPECT_NEAR(ev, expected, 0.02f) << fps << " fps: 同じ経過時間で露出が違う(フレームレート依存)";
		}
	}

	// ---- 明順応(暗 → 明)は speedUp、暗順応(明 → 暗)は speedDown で、それぞれ解析解どおりに進む。 ----
	TEST_F(AutoExposureTest, BrighteningAndDarkeningUseTheirOwnSpeeds)
	{
		ExposureParams settings{};
		settings.speedUp = 3.0f;
		settings.speedDown = 1.0f;
		const rhi::TextureHandle dark{ CreateHdr(u8"AutoExposureSpeedDark", 64, 64, kDarkLuminance) };
		const rhi::TextureHandle bright{ CreateHdr(u8"AutoExposureSpeedBright", 64, 64, kBrightLuminance) };
		const float darkEv{ Run(dark, ImmediateSettings()).ev100 };
		const float brightEv{ Run(bright, ImmediateSettings()).ev100 };

		constexpr double kDuration{ 0.5 };
		constexpr uint32_t kFrames{ 30 };
		// 暗 → 明(トンネルを出る): speedUp。
		BeginSession();
		RunFrames(dark, settings, 1);
		RunFrames(bright, settings, kFrames, kDuration / kFrames);
		const float up{ ReadState().ev100 };
		const float upExpected{ brightEv + (darkEv - brightEv) * std::exp(-settings.speedUp * static_cast<float>(kDuration)) };
		// 明 → 暗(トンネルに入る): speedDown。
		BeginSession();
		RunFrames(bright, settings, 1);
		RunFrames(dark, settings, kFrames, kDuration / kFrames);
		const float down{ ReadState().ev100 };
		const float downExpected{ darkEv + (brightEv - darkEv) * std::exp(-settings.speedDown * static_cast<float>(kDuration)) };
		// 進んだ割合(1 = 目標へ到達)。
		const float upProgress{ (up - darkEv) / (brightEv - darkEv) };
		const float downProgress{ (brightEv - down) / (brightEv - darkEv) };
		std::printf("[exposure speed] 明順応 EV %.3f(解析解 %.3f・進み %.0f%%)/ 暗順応 EV %.3f(解析解 %.3f・進み %.0f%%)\n",
			up, upExpected, upProgress * 100.0f, down, downExpected, downProgress * 100.0f);
		EXPECT_NEAR(up, upExpected, 0.02f) << "明順応が speedUp で進んでいない";
		EXPECT_NEAR(down, downExpected, 0.02f) << "暗順応が speedDown で進んでいない";
		EXPECT_GT(upProgress, downProgress + 0.3f) << "明順応(speedUp 3)が暗順応(speedDown 1)より速くない";
	}

	// ---- 経過時間 0(時刻が進まないフレーム)なら露出は動かない。時刻が進めば続きから進む。 ----
	// (描画の時刻は実時間なので一時停止では止まらない = PlayPause.md §3.3。ここは「経過 0 なら動かない」という式の性質)
	TEST_F(AutoExposureTest, NoElapsedTimeMeansNoAdaptation)
	{
		ExposureParams settings{};
		settings.speedUp = 3.0f;
		const rhi::TextureHandle dark{ CreateHdr(u8"AutoExposurePauseDark", 64, 64, kDarkLuminance) };
		const rhi::TextureHandle bright{ CreateHdr(u8"AutoExposurePauseBright", 64, 64, kBrightLuminance) };
		BeginSession();
		RunFrames(dark, settings, 1);
		RunFrames(bright, settings, 6, 1.0 / 60.0); // 少し明順応させる
		const float beforePause{ ReadState().ev100 };
		RunFrames(bright, settings, 120, 0.0); // 時刻が止まったまま 120 フレーム描く
		const float afterPause{ ReadState().ev100 };
		RunFrames(bright, settings, 6, 1.0 / 60.0); // 再開
		const float resumed{ ReadState().ev100 };
		std::printf("[exposure no-elapsed] 前 EV %.4f / 経過 0 で 120 フレーム後 %.4f / 再開後 %.4f\n", beforePause, afterPause, resumed);
		EXPECT_EQ(afterPause, beforePause) << "経過時間 0 のフレームで露出が動いた";
		EXPECT_GT(resumed, afterPause + 0.05f) << "再開しても露出が進まない";
	}

	// ---- 長い引っかかり(1 フレームが 2 秒)でも 1 フレームの進み幅は上限(0.1 秒ぶん)で止まる。巻き戻った時刻は 0 秒扱い。 ----
	TEST_F(AutoExposureTest, LongHitchIsClampedAndTimeGoingBackwardsIsIgnored)
	{
		ExposureParams settings{};
		settings.speedUp = 3.0f;
		const rhi::TextureHandle dark{ CreateHdr(u8"AutoExposureHitchDark", 64, 64, kDarkLuminance) };
		const rhi::TextureHandle bright{ CreateHdr(u8"AutoExposureHitchBright", 64, 64, kBrightLuminance) };
		const float darkEv{ Run(dark, ImmediateSettings()).ev100 };
		const float brightEv{ Run(bright, ImmediateSettings()).ev100 };

		BeginSession();
		RunFrames(dark, settings, 1);
		RunFrames(bright, settings, 1, 2.0); // 2 秒の引っかかり → 0.1 秒として進む
		const float hitch{ ReadState().ev100 };
		const float hitchExpected{ brightEv + (darkEv - brightEv) * std::exp(-settings.speedUp * 0.1f) };
		RunFrames(bright, settings, 1, -5.0); // 時刻の巻き戻り(新しい Play・時計の付け替え)→ 0 秒
		const float backwards{ ReadState().ev100 };
		std::printf("[exposure hitch] 2 秒の 1 フレーム: EV %.3f(0.1 秒の解析解 %.3f)/ 巻き戻り後 %.3f\n", hitch, hitchExpected, backwards);
		EXPECT_NEAR(hitch, hitchExpected, 0.02f) << "長い引っかかりで 1 フレームの進み幅が上限を超えた";
		EXPECT_TRUE(std::isfinite(backwards));
		EXPECT_EQ(backwards, hitch) << "時刻が巻き戻ったフレームで露出が動いた";
		// 巻き戻った時刻が新しい基準になり、次に進んだぶんから再開する(前の時刻に追いつくまで止まる、にならない)。
		RunFrames(bright, settings, 1, 1.0 / 60.0);
		const float resumed{ ReadState().ev100 };
		const float resumedExpected{ brightEv + (hitch - brightEv) * std::exp(-settings.speedUp / 60.0f) };
		std::printf("[exposure hitch] 巻き戻り後に 1/60 秒: EV %.4f(解析解 %.4f)\n", resumed, resumedExpected);
		EXPECT_NEAR(resumed, resumedExpected, 0.01f) << "時刻が巻き戻った後、適応が再開しない";
	}
}
