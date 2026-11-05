#pragma once
#include <ZnCore/Misc/EnumBitFlags.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <type_traits>

/**
* RHIのバックエンド非依存な型定義。
*
* 設計方針:
* - リソースは不透明ハンドル(index + generation)。参照カウントや仮想クラスは持たない。
* - バインディングはbindless一本。SRV/UAVはグローバルディスクリプタヒープのインデックス、
*   定数はルート定数(プッシュ定数)とGPU仮想アドレスで渡す。
* - バリアはリソース非紐付けのグローバルバリア。レイアウト遷移が必要なテクスチャだけTextureBarrierを使う。
* - RHIはリソースステートを追跡しない。before/afterは呼び出し側(RenderGraph)の責任。
* - Device変更系API(Create/Destroy/Submit/フレーム制御)は単一スレッド前提。並列化するのはコマンド記録のみ。
*/
namespace zen::rhi
{
	class PipelineLibraryStore;
	//----------------------------------------------------------------------
	// 定数
	//----------------------------------------------------------------------

	inline constexpr uint32_t MaxColorAttachments = 8;
	/** ルートシグネチャ全体のハードウェア予算(DWORD単位、D3D12仕様)。
	* 実際の push 定数予算(何DWORD使うか)はポリシーなので GlobalRootSignatureDesc で注入される。 */
	inline constexpr uint32_t MaxRootSignatureDwords = 64;
	/** CPUが先行できる最大フレーム数。トランジェントアロケータのリング数。 */
	inline constexpr uint32_t MaxFramesInFlight = 3;

	inline constexpr uint32_t InvalidBindlessIndex = 0xFFFFFFFFu;
	/** GPU タイムスタンプの無効 index(フレーム内予算満杯時に AllocateTimestamp が返す=計測スキップ)。 */
	inline constexpr uint32_t InvalidTimestampIndex = 0xFFFFFFFFu;

	/** bindless ディスクリプタヒープのスロット番号。シェーダへは push/pass 定数の uint として渡す。 */
	using DescriptorIndex = uint32_t;
	inline constexpr uint64_t BeginningOfGPUTime = 1;

	/** GPU仮想アドレス。バッファはディスクリプタを介さずこれで参照する。 */
	using GpuVirtualAddress = uint64_t;

	//----------------------------------------------------------------------
	// ハンドル
	//----------------------------------------------------------------------

	/**
	* リソースを指す不透明ハンドル。
	* indexはDevice内部プールのスロット番号、generationはuse-after-free検出用。
	*/
	template<typename Tag>
	struct THandle final
	{
		uint32_t index{ 0xFFFFFFFFu };
		uint32_t generation{ 0 };

		[[nodiscard]] constexpr bool IsValid() const noexcept { return index != 0xFFFFFFFFu; }
		[[nodiscard]] constexpr bool operator==(const THandle&) const noexcept = default;
	};

	using TextureHandle = THandle<struct TextureHandleTag>;
	/**
	* Sampler Feedback(MinMip)のフィードバックマップ。対になるテクスチャ(paired)と同じ寸法・mip 数を持ち、
	* シェーダの WriteSamplerFeedback* が「その領域でサンプルが触れた最も細かい mip」を記録する(D3D12 のみ。
	* Device::SupportsSamplerFeedback が false なら作れない)。
	*/
	using SamplerFeedbackHandle = THandle<struct SamplerFeedbackHandleTag>;
	using BufferHandle = THandle<struct BufferHandleTag>;
	using PipelineHandle = THandle<struct PipelineHandleTag>;
	/**
	* 動的サンプラ。bindless サンプラヒープの 1 スロット(Device::GetSamplerIndex でシェーダへ渡す index を得る)。
	* 静的サンプラ(ルートシグネチャ焼き込み)が既定の高速路で、こちらはマテリアル等が実行時に決める
	* フィルタ/アドレス/LOD 設定の組み合わせ用。
	*/
	using SamplerHandle = THandle<struct SamplerHandleTag>;
	/** GPUヒープ。Placedリソースの配置先で、エイリアシング(同一メモリの時分割)が可能。 */
	using HeapHandle = THandle<struct HeapHandleTag>;
	/** レイトレース加速構造(BLAS/TLAS)。TLAS は bindless SRV でシェーダの RayQuery から参照する。 */
	using AccelStructHandle = THandle<struct AccelStructHandleTag>;

	//----------------------------------------------------------------------
	// 基本enum
	//----------------------------------------------------------------------

	enum class CommandQueueType : uint8_t
	{
		Graphics = 0,
		Compute,
		Copy,

		Count
	};

	/**
	* 検証の強さ(Debug ビルドだけで効く。Profile / Retail は常に検証なし)。設定はデバイスファクトリでデバイスごとに閉じる
	* (例外 = PIX 選択時・ファクトリや独立デバイスが使えない環境ではプロセス全体に残る。DeviceD3D12.cpp の CreateDeviceD3D12)。
	* - Full: デバッグレイヤ + GPU-based validation(GBV)。シェーダを計測用に書き換えるので PSO 生成も実行も数倍遅い。
	*   GBV でしか拾えないもの = 一様でない DescriptorHandle の nonuniform 付け忘れ(ERROR 1451)・GPU から見た
	*   リソース状態 / レイアウトの不一致・範囲外のディスクリプタ参照。
	* - DebugLayer: デバッグレイヤだけ(API の使い方・バリア・状態の CPU 側検査)。
	* - Disabled: 検証なし。
	*/
	enum class ValidationLevel : uint8_t
	{
		Full,
		DebugLayer,
		Disabled
	};

	/**
	* GPUプロファイラのバックエンド(PIXとTracyは排他)。起動時に決めてDeviceDescで渡す。
	* 選択ロジックはコンポジションルート(EngineLoop)が持ち、RHIは結果だけ受け取る。
	*/
	enum class GpuProfilerBackend : uint8_t
	{
		None,
		Pix,
		Tracy
	};

	enum class ResultCode : uint32_t
	{
		Success = 0,
		Failure,
		InvalidArgument,
		OutOfMemory,
		NotImplemented,
		InvalidOperation,
		/** 機能フロア(SM6.6 / ResourceBindingTier3 / EnhancedBarriers)を満たさないハードウェア。 */
		UnsupportedHardware
	};

	enum class TextureFormat : uint8_t
	{
		Undefined = 0,
		R8_Unorm,
		R8_Uint,
		R8_Sint,
		R16_Uint,
		R16_Sint,
		R16_Float,
		R8G8_Unorm,
		R8G8_Uint,
		R32_Uint,
		R32_Sint,
		R32_Float,
		R16G16_Uint,
		R16G16_Sint,
		R16G16_Float,
		R8G8B8A8_Unorm,
		R8G8B8A8_Uint,
		R8G8B8A8_Snorm,
		B8G8R8A8_Unorm,
		R9G9B9E5_Ufloat,
		R10G10B10A2_Unorm,
		R11G11B10_Float,
		R16G16B16A16_Float,
		R32G32_Uint,
		R32G32_Float,
		R32G32B32A32_Float,

		// 深度フォーマット。リソースはTypelessで確保され、SRVは対応するカラーフォーマットで作られる。
		D16_Unorm,
		D32_Float,
		D32_Float_S8_Uint,

		Bc1Rgba_Unorm, // DXT1
		Bc2Rgba_Unorm, // DXT3
		Bc3Rgba_Unorm, // DXT5
		Bc4R_Unorm,
		Bc5Rg_Unorm,
		Bc6HRgb_Float,  // BC6H SF16(符号付き half)
		Bc7Rgba_Unorm,
		Bc6HRgb_Ufloat, // BC6H UF16(符号なし half。ランタイム BC6H 圧縮の出力。末尾追記=既存値保存)
		R32G32B32A32_Uint, // uint4(BC ブロック中間テクスチャ等。末尾追記=既存値保存)
		R16_Unorm,         // 地形ハイトマップ等の 16bit 正規化単チャネル(末尾追記=既存値保存)

		Count
	};

	/**
	* フォーマットの物理レイアウト情報(ブロック寸法・ブロックあたりバイト数・深度/ステンシル有無)。
	* 非圧縮フォーマットは 1x1 ブロック = 1 ピクセル。アップロードレイアウトの算出、部分コピーの
	* 境界検証、メモリ見積もりなど、バックエンド非依存で寸法計算をしたい箇所の正典。
	*
	* 由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の
	* get_texture_format_info(): 「フォーマット → ブロック寸法/バイト数/深度・ステンシル有無」を
	* constexpr 表で返す設計を、Zen の TextureFormat 列挙に合わせて再構成したもの。
	*/
	/** 形式名(ログ・診断用。列挙子名そのまま)。 */
	[[nodiscard]] constexpr const char8_t* GetTextureFormatName(const TextureFormat format) noexcept
	{
		switch (format)
		{
		case TextureFormat::Undefined: return u8"Undefined";
		case TextureFormat::R8_Unorm: return u8"R8_Unorm";
		case TextureFormat::R8_Uint: return u8"R8_Uint";
		case TextureFormat::R8_Sint: return u8"R8_Sint";
		case TextureFormat::R16_Uint: return u8"R16_Uint";
		case TextureFormat::R16_Sint: return u8"R16_Sint";
		case TextureFormat::R16_Float: return u8"R16_Float";
		case TextureFormat::R8G8_Unorm: return u8"R8G8_Unorm";
		case TextureFormat::R8G8_Uint: return u8"R8G8_Uint";
		case TextureFormat::R32_Uint: return u8"R32_Uint";
		case TextureFormat::R32_Sint: return u8"R32_Sint";
		case TextureFormat::R32_Float: return u8"R32_Float";
		case TextureFormat::R16G16_Uint: return u8"R16G16_Uint";
		case TextureFormat::R16G16_Sint: return u8"R16G16_Sint";
		case TextureFormat::R16G16_Float: return u8"R16G16_Float";
		case TextureFormat::R8G8B8A8_Unorm: return u8"R8G8B8A8_Unorm";
		case TextureFormat::R8G8B8A8_Uint: return u8"R8G8B8A8_Uint";
		case TextureFormat::R8G8B8A8_Snorm: return u8"R8G8B8A8_Snorm";
		case TextureFormat::B8G8R8A8_Unorm: return u8"B8G8R8A8_Unorm";
		case TextureFormat::R9G9B9E5_Ufloat: return u8"R9G9B9E5_Ufloat";
		case TextureFormat::R10G10B10A2_Unorm: return u8"R10G10B10A2_Unorm";
		case TextureFormat::R11G11B10_Float: return u8"R11G11B10_Float";
		case TextureFormat::R16G16B16A16_Float: return u8"R16G16B16A16_Float";
		case TextureFormat::R32G32_Uint: return u8"R32G32_Uint";
		case TextureFormat::R32G32_Float: return u8"R32G32_Float";
		case TextureFormat::R32G32B32A32_Float: return u8"R32G32B32A32_Float";
		case TextureFormat::D16_Unorm: return u8"D16_Unorm";
		case TextureFormat::D32_Float: return u8"D32_Float";
		case TextureFormat::D32_Float_S8_Uint: return u8"D32_Float_S8_Uint";
		case TextureFormat::Bc1Rgba_Unorm: return u8"Bc1Rgba_Unorm";
		case TextureFormat::Bc2Rgba_Unorm: return u8"Bc2Rgba_Unorm";
		case TextureFormat::Bc3Rgba_Unorm: return u8"Bc3Rgba_Unorm";
		case TextureFormat::Bc4R_Unorm: return u8"Bc4R_Unorm";
		case TextureFormat::Bc5Rg_Unorm: return u8"Bc5Rg_Unorm";
		case TextureFormat::Bc6HRgb_Float: return u8"Bc6HRgb_Float";
		case TextureFormat::Bc7Rgba_Unorm: return u8"Bc7Rgba_Unorm";
		case TextureFormat::Bc6HRgb_Ufloat: return u8"Bc6HRgb_Ufloat";
		case TextureFormat::R32G32B32A32_Uint: return u8"R32G32B32A32_Uint";
		case TextureFormat::R16_Unorm: return u8"R16_Unorm";
		case TextureFormat::Count: break;
		}
		return u8"?";
	}

	struct TextureFormatInfo final
	{
		uint8_t blockWidth{ 1 };
		uint8_t blockHeight{ 1 };
		uint8_t bytesPerBlock{ 0 }; // 0 = Undefined
		bool hasDepth{ false };
		bool hasStencil{ false };

		[[nodiscard]] constexpr bool IsCompressed() const noexcept { return blockWidth > 1 || blockHeight > 1; }

		/** 幅 width ピクセルの 1 行(ブロック行)が占める実データバイト数(ピッチ整列前)。 */
		[[nodiscard]] constexpr uint64_t RowSizeInBytes(uint32_t width) const noexcept
		{
			return static_cast<uint64_t>((width + blockWidth - 1) / blockWidth) * bytesPerBlock;
		}

		/** 高さ height ピクセルが占めるブロック行数。 */
		[[nodiscard]] constexpr uint32_t NumRows(uint32_t height) const noexcept
		{
			return (height + blockHeight - 1) / blockHeight;
		}
	};

	[[nodiscard]] constexpr TextureFormatInfo GetTextureFormatInfo(TextureFormat format) noexcept
	{
		switch (format)
		{
		case TextureFormat::R8_Unorm:
		case TextureFormat::R8_Uint:
		case TextureFormat::R8_Sint:
			return { .bytesPerBlock = 1 };

		case TextureFormat::R16_Uint:
		case TextureFormat::R16_Sint:
		case TextureFormat::R16_Float:
		case TextureFormat::R16_Unorm:
		case TextureFormat::R8G8_Unorm:
		case TextureFormat::R8G8_Uint:
			return { .bytesPerBlock = 2 };
		case TextureFormat::D16_Unorm:
			return { .bytesPerBlock = 2, .hasDepth = true };

		case TextureFormat::R32_Uint:
		case TextureFormat::R32_Sint:
		case TextureFormat::R32_Float:
		case TextureFormat::R16G16_Uint:
		case TextureFormat::R16G16_Sint:
		case TextureFormat::R16G16_Float:
		case TextureFormat::R8G8B8A8_Unorm:
		case TextureFormat::R8G8B8A8_Uint:
		case TextureFormat::R8G8B8A8_Snorm:
		case TextureFormat::B8G8R8A8_Unorm:
		case TextureFormat::R9G9B9E5_Ufloat:
		case TextureFormat::R10G10B10A2_Unorm:
		case TextureFormat::R11G11B10_Float:
			return { .bytesPerBlock = 4 };
		case TextureFormat::D32_Float:
			return { .bytesPerBlock = 4, .hasDepth = true };

		case TextureFormat::R16G16B16A16_Float:
		case TextureFormat::R32G32_Uint:
		case TextureFormat::R32G32_Float:
			return { .bytesPerBlock = 8 };
		case TextureFormat::D32_Float_S8_Uint:
			// D3D12 の R32G8X24 は 8 バイト/ピクセル(深度 4B + ステンシル 1B + パディング 3B)。
			return { .bytesPerBlock = 8, .hasDepth = true, .hasStencil = true };

		case TextureFormat::R32G32B32A32_Float:
		case TextureFormat::R32G32B32A32_Uint:
			return { .bytesPerBlock = 16 };

		case TextureFormat::Bc1Rgba_Unorm:
		case TextureFormat::Bc4R_Unorm:
			return { .blockWidth = 4, .blockHeight = 4, .bytesPerBlock = 8 };
		case TextureFormat::Bc2Rgba_Unorm:
		case TextureFormat::Bc3Rgba_Unorm:
		case TextureFormat::Bc5Rg_Unorm:
		case TextureFormat::Bc6HRgb_Float:
		case TextureFormat::Bc6HRgb_Ufloat:
		case TextureFormat::Bc7Rgba_Unorm:
			return { .blockWidth = 4, .blockHeight = 4, .bytesPerBlock = 16 };

		case TextureFormat::Undefined:
		case TextureFormat::Count:
		default:
			return {};
		}
	}

	/** 深度プレーンを持つフォーマット(表 hasDepth と同義。表が唯一の真実)。 */
	[[nodiscard]] constexpr bool IsDepthFormat(TextureFormat format) noexcept
	{
		return GetTextureFormatInfo(format).hasDepth;
	}

	[[nodiscard]] constexpr bool IsStencilFormat(TextureFormat format) noexcept
	{
		return GetTextureFormatInfo(format).hasStencil;
	}

	[[nodiscard]] constexpr bool IsBlockCompressedFormat(TextureFormat format) noexcept
	{
		return GetTextureFormatInfo(format).IsCompressed();
	}

	enum class IndexFormat : uint8_t
	{
		Uint16 = 0,
		Uint32
	};

	enum class PrimitiveTopology : uint8_t
	{
		TriangleList = 0,
		TriangleStrip,
		LineList,
		PointList
	};

	//----------------------------------------------------------------------
	// バリア
	//----------------------------------------------------------------------

	/**
	* AccessとStageを統合したフラグ。
	* D3D12 Enhanced BarriersのSYNC/ACCESS、Vulkan sync2のSTAGE/ACCESSにほぼ1:1で対応する。
	*/
	enum class PipelineAccess : uint32_t
	{
		Undefined = 0,

		// Read系
		Present = 1 << 0,
		SrvCompute = 1 << 1,
		SrvPixel = 1 << 2,
		SrvNonPixel = 1 << 3,
		CopySrc = 1 << 4,
		DsvRead = 1 << 5,
		IndexRead = 1 << 6,
		IndirectArgs = 1 << 7,

		// Write系
		Rtv = 1 << 8,
		CopyDst = 1 << 9,
		DsvWrite = 1 << 10,

		// ReadWrite系
		UavCompute = 1 << 11,
		UavGraphics = 1 << 12,

		// レイトレース加速構造。Build は BLAS/TLAS のビルド(書き込み+入力 BLAS の読み)、
		// Read はシェーダの RayQuery からの参照。
		AccelStructBuild = 1 << 13,
		AccelStructRead = 1 << 14,

		// グラフィックスの定数バッファ読み(root CBV)。GPU 生成の定数(SDSM の GPU フィット等)を
		// b1 等で読むパスの依存宣言用(SRV 扱いだと enhanced barriers のアクセス種別が合わない)。
		CbvGraphics = 1 << 15,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(PipelineAccess)

	/**
	* テクスチャのレイアウトクラス。
	* このクラスが変わる遷移はTextureBarrier(レイアウト遷移)が必要で、
	* 変わらない遷移はグローバルバリアで表現できる。RenderGraphのバリア振り分けに使う。
	*/
	enum class TextureLayoutClass : uint8_t
	{
		Undefined = 0,
		ShaderRead,
		RenderTarget,
		DepthStencilWrite,
		DepthStencilRead,
		GenericRead, // 複数種の読み取り併用(readOnly depth + SRV / SRV + コピー元)。D3D12 の GENERIC_READ に対応
		UnorderedAccess,
		CopySource,
		CopyDest,
		Present
	};

	[[nodiscard]] constexpr TextureLayoutClass GetTextureLayoutClass(PipelineAccess access) noexcept
	{
		const auto has = [access](PipelineAccess flag)
		{
			return (static_cast<uint32_t>(access) & static_cast<uint32_t>(flag)) != 0;
		};

		// D3D12バックエンドのToTextureLayoutと同じ優先順位であること。
		if (access == PipelineAccess::Undefined)
		{
			return TextureLayoutClass::Undefined;
		}
		if (has(PipelineAccess::Rtv))
		{
			return TextureLayoutClass::RenderTarget;
		}
		if (has(PipelineAccess::DsvWrite))
		{
			return TextureLayoutClass::DepthStencilWrite;
		}
		if (has(PipelineAccess::DsvRead))
		{
			// readOnly depth と SRV の同時読みは GENERIC_READ(D3D12 側 ToTextureLayout と同じ優先順位)。
			if (has(PipelineAccess::SrvCompute) || has(PipelineAccess::SrvPixel) || has(PipelineAccess::SrvNonPixel))
			{
				return TextureLayoutClass::GenericRead;
			}
			return TextureLayoutClass::DepthStencilRead;
		}
		if (has(PipelineAccess::UavCompute) || has(PipelineAccess::UavGraphics))
		{
			return TextureLayoutClass::UnorderedAccess;
		}
		if (has(PipelineAccess::CopyDst))
		{
			return TextureLayoutClass::CopyDest;
		}
		if (has(PipelineAccess::SrvCompute) || has(PipelineAccess::SrvPixel) || has(PipelineAccess::SrvNonPixel))
		{
			// シェーダ読み + コピー元読みの併用も GENERIC_READ(D3D12 側 ToTextureLayout と同じ優先順位)。
			if (has(PipelineAccess::CopySrc))
			{
				return TextureLayoutClass::GenericRead;
			}
			return TextureLayoutClass::ShaderRead;
		}
		if (has(PipelineAccess::CopySrc))
		{
			return TextureLayoutClass::CopySource;
		}
		if (has(PipelineAccess::Present))
		{
			return TextureLayoutClass::Present;
		}
		return TextureLayoutClass::Undefined;
	}

	/**
	* リソース非紐付けのグローバルバリア。
	* 「beforeのアクセスがすべて完了してからafterのアクセスを開始する」ことだけを表す。
	*/
	struct GlobalBarrier final
	{
		PipelineAccess before{ PipelineAccess::Undefined };
		PipelineAccess after{ PipelineAccess::Undefined };
	};

	/**
	* テクスチャのサブリソース範囲(mip × array slice)。既定値 = 全サブリソース。
	* 規約は TextureViewDesc と同じ「count 0 = base から残り全部」。cube 面は array slice として扱う。
	*/
	struct TextureSubresourceRange final
	{
		uint8_t baseMip{ 0 };
		uint8_t mipCount{ 0 };    // 0 = baseMip から残り全部
		uint16_t firstSlice{ 0 };
		uint16_t sliceCount{ 0 }; // 0 = firstSlice から残り全部

		[[nodiscard]] constexpr bool IsAllSubresources() const noexcept
		{
			return baseMip == 0 && mipCount == 0 && firstSlice == 0 && sliceCount == 0;
		}
		bool operator==(const TextureSubresourceRange&) const = default;
	};

	/**
	* レイアウト遷移を伴うテクスチャ専用バリア。
	* レイアウトを持つハードウェア(PC)のためのもので、グローバルバリアで表現できないケースにのみ使う。
	* beforeがUndefinedの場合、内容は破棄される。
	*/
	struct TextureBarrier final
	{
		TextureHandle texture{};
		PipelineAccess before{ PipelineAccess::Undefined };
		PipelineAccess after{ PipelineAccess::Undefined };

		/** 遷移対象のサブリソース範囲(既定 = 全サブリソース)。mip チェーン内 read/write の分離に使う。 */
		TextureSubresourceRange subresources{};

		/**
		* 内容を破棄する(エイリアシングの有効化)。
		* beforeのアクセスとは同期するが、レイアウト・内容は引き継がない。
		* 同一メモリを共有していた別リソースの使用後に、このリソースを使い始めるときに指定する。
		*/
		bool discard{ false };

		/**
		* 前後のアクセスとの同期はキューの境界が済ませる(前 = 別キューの完了をフェンスで待った後、後 = 次の使用は
		* 後の ExecuteCommandLists)。レイアウトだけを before から after へ移す(D3D12: Sync = NONE / Access = NO_ACCESS。
		* Layout は before → after)。バリアだけの提出でも GPU を待たせない(D3D12 警告 1356 の指示する形)。
		*/
		bool externallySynchronized{ false };
	};

	/**
	* このアクセスがコンピュートキューで実行可能かどうか。
	* 非同期コンピュートのパスはこれを満たすアクセスしか宣言できない
	* (Rtv/Dsv/SrvPixel等への遷移はグラフィックスキュー側で行う必要がある)。
	*/
	inline constexpr uint32_t kComputeQueueCompatibleAccessMask
	{
		static_cast<uint32_t>(PipelineAccess::SrvCompute)
		| static_cast<uint32_t>(PipelineAccess::UavCompute)
		| static_cast<uint32_t>(PipelineAccess::CopySrc)
		| static_cast<uint32_t>(PipelineAccess::CopyDst)
		| static_cast<uint32_t>(PipelineAccess::IndirectArgs)
	};

	[[nodiscard]] constexpr bool IsComputeQueueCompatible(PipelineAccess access) noexcept
	{
		return (static_cast<uint32_t>(access) & ~kComputeQueueCompatibleAccessMask) == 0;
	}

	/**
	* access のうちコンピュートキューで扱える部分(読みの和集合からコンピュートキューの読み手の遷移先を作る)。
	* 例: readOnly DSV + SRV の和集合は D3D12 で DIRECT_QUEUE_GENERIC_READ(direct キュー専用)になるので、
	* compute キューの読み手はそのうち SrvCompute だけへ遷移する。
	*/
	[[nodiscard]] constexpr PipelineAccess ComputeQueueCompatibleSubset(PipelineAccess access) noexcept
	{
		return static_cast<PipelineAccess>(static_cast<uint32_t>(access) & kComputeQueueCompatibleAccessMask);
	}

	//----------------------------------------------------------------------
	// リソースDesc
	//----------------------------------------------------------------------

	/** Placedリソースの配置に必要なメモリ要件。 */
	struct MemoryRequirements final
	{
		uint64_t sizeInBytes{ 0 };
		uint64_t alignment{ 0 };
	};

	/**
	* 常駐優先度(VRAM が足りないとき、OS のビデオメモリマネージャがどれを先にシステムメモリへ退避するかのヒント)。
	* 退避されたメモリを GPU は PCIe 越しに読み書きするので、毎フレーム GPU が書く RT/UAV ほど被害が大きい。
	* D3D12 は用途フラグの無いヒープ(ResourceHeapTier2 で全種類を置くヒープ)の中身を知らず Normal 扱いにするため、
	* RT/UAV を置くメモリは明示的に High にする。
	*/
	enum class ResidencyPriority : uint8_t
	{
		Normal,
		High,
	};

	//----------------------------------------------------------------------
	// 予約(タイル)テクスチャ — テクスチャストリーミング用
	//----------------------------------------------------------------------

	/**
	* bindless リソースヒープの先頭に予約する既知の SRV 番号(シェーダが定数で参照する全体共通のバッファ用)。
	* 値はシェーダ側の定数と一致させる(ZnShaders/Scene/ZenMaterial.slang の kWellKnownSrv*)。
	* 起動時に 1 回 Device::BindWellKnownBufferSrv で結び、以後差し替えない(GPU が読んでいる間に書き換えない)。
	* 結ぶ前は null SRV(読み出しは 0)。
	*/
	/** bindless ヒープの容量(全バックエンド共通の契約。SRV index はこの範囲に収まる。上限は Tier3 の 1M)。 */
	inline constexpr uint32_t BindlessResourceCapacity = 64 * 1024;
	inline constexpr uint32_t BindlessSamplerCapacity = 256;

	enum class WellKnownSrv : uint32_t
	{
		TextureMinMip = 0, // テクスチャストリーミングの常駐下限 mip 表(bindless SRV index ごとに 1 バイト)
		Count
	};
	inline constexpr uint32_t WellKnownSrvSlotCount = 4; // 予約する番号の数(Count 以上。空きは将来用)
	static_assert(static_cast<uint32_t>(WellKnownSrv::Count) <= WellKnownSrvSlotCount);

	/** 予約テクスチャのタイル 1 枚の大きさ(D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES)。 */
	inline constexpr uint64_t ReservedTileSizeInBytes = 64 * 1024;
	inline constexpr uint32_t MaxReservedTextureMips = 16;

	/**
	* 予約テクスチャのタイル構成(Device::GetReservedTextureTiling)。
	* mip 0..numStandardMips-1 は mip 単位でマップでき、それより小さい末尾の mip(mip tail)は 1 単位でしかマップできない。
	*/
	struct ReservedTextureTiling final
	{
		uint32_t tileWidthTexels{ 0 };  // タイル 1 枚の texel 寸法(形式で決まる。BC1 は 512x256、BC7 は 256x256)
		uint32_t tileHeightTexels{ 0 };
		uint8_t numStandardMips{ 0 };
		uint8_t numPackedMips{ 0 };
		uint32_t packedTileCount{ 0 };  // mip tail のタイル数(numPackedMips = 0 なら 0)
		uint32_t mipWidthInTiles[MaxReservedTextureMips]{};
		uint32_t mipHeightInTiles[MaxReservedTextureMips]{};

		[[nodiscard]] uint32_t MipTileCount(const uint32_t mip) const noexcept
		{
			return mip < numStandardMips ? mipWidthInTiles[mip] * mipHeightInTiles[mip] : 0u;
		}
		/** mip tail の先頭 mip(= numStandardMips)。 */
		[[nodiscard]] uint32_t FirstPackedMip() const noexcept { return numStandardMips; }
	};

	/**
	* 予約テクスチャのマップ更新 1 件(Device::UpdateReservedTextureMappings)。
	* 対象は mip 1 枚(または mip tail)の中のタイル列 [firstTile, firstTile + tileCount)(タイルは行優先の線形順)で、
	* ヒープ内の連続範囲 [heapTileOffset, heapTileOffset + tileCount) へ割り当てる。1 枚の mip を複数のヒープ/範囲に
	* 分けて置ける(空きの断片を埋める)。tileCount = 0 は firstTile から残り全部。heap が無効ならアンマップ。
	*/
	struct ReservedTileMapping final
	{
		uint8_t mip{ 0 };             // 対象 mip(packedMipTail なら無視)
		bool packedMipTail{ false };
		HeapHandle heap{};            // 無効 = アンマップ(以後その領域の読み出しは 0)
		uint32_t heapTileOffset{ 0 };
		uint32_t firstTile{ 0 };      // mip 内の先頭タイル(線形 index)
		uint32_t tileCount{ 0 };      // 0 = 残り全部
	};

	/** ローカル(専用)ビデオメモリの状況(Device::GetVideoMemoryStatus。BeginFrame ごとに更新)。 */
	struct VideoMemoryStatus final
	{
		/** OS が割り当てた予算[bytes]。他プロセスの使用に応じて OS が動的に変える(物理 VRAM 量ではない)。0 = 不明。 */
		uint64_t budgetBytes{ 0 };
		/** このプロセスの使用量[bytes]。 */
		uint64_t usageBytes{ 0 };
		/** OS から予算変更の通知を受けた回数(前回値と比べて変化を検出する)。 */
		uint32_t budgetChangeCount{ 0 };

		[[nodiscard]] bool IsKnown() const noexcept { return budgetBytes != 0; }
		/** 使用量が予算を超えている = OS がこのプロセスのメモリを退避し始める状態。 */
		[[nodiscard]] bool IsOverBudget() const noexcept { return budgetBytes != 0 && usageBytes > budgetBytes; }
	};

	/**
	* メモリのアクセスクラス。
	* UMA(コンソール)ではUploadがそのままGPUメモリになり、NUMA(PC)ではシステムメモリ上のアップロードヒープになる。
	*/
	enum class MemoryAccess : uint8_t
	{
		GpuOnly = 0,
		Upload,
		Readback
	};

	enum class BufferUsage : uint16_t
	{
		None = 0,
		CopySrc = 0x01,
		CopyDst = 0x02,
		ShaderResource = 0x04,  /// bindlessのraw SRV(ByteAddressBuffer)を作成する。
		UnorderedAccess = 0x08, /// bindlessのraw UAV(RWByteAddressBuffer)を作成する。
		Index = 0x10,
		Indirect = 0x20,
		Constant = 0x40,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(BufferUsage)

	struct BufferDesc final
	{
		uint64_t sizeInBytes{ 0 };
		BufferUsage usage{ BufferUsage::None };
		MemoryAccess memory{ MemoryAccess::GpuOnly };
		const char8_t* debugName{ nullptr };
	};

	//----------------------------------------------------------------------
	// レイトレース加速構造(BLAS/TLAS)
	//
	// 対象はインラインレイトレース(シェーダ内 RayQuery)のみ。専用のレイトレースパイプライン/
	// シェーダテーブルは持たない(bindless 一本化の方針と揃える: TLAS は SRV index で参照する)。
	// 生成は Device(サイズ確定+バッファ確保)、ビルドは CommandContext(GPU 実行)。
	// ビルド→参照の同期は PipelineAccess::AccelStructBuild/AccelStructRead のグローバルバリア。
	//----------------------------------------------------------------------

	/** BLAS の三角形ジオメトリ 1 レンジ(頂点は先頭 12B が float3 position の前提)。 */
	struct BlasTriangleGeometry final
	{
		BufferHandle vertexBuffer{};
		uint64_t vertexOffsetBytes{ 0 };
		uint32_t vertexCount{ 0 };
		uint32_t vertexStrideBytes{ 0 };
		BufferHandle indexBuffer{};
		uint64_t indexOffsetBytes{ 0 };
		uint32_t indexCount{ 0 };
		bool uint16Indices{ false }; // false = 32bit インデックス
		bool opaque{ true };         // 不透明(any-hit 不要)。アルファテストを撃ちたい場合 false
		/**
		* true = 頂点位置を R16G16B16A16_SNORM で読む(量子化頂点の直読み。w=パディングは無視される)。
		* 復元(bias+scale)は BLAS ではなく TLAS インスタンス変換に合成する(呼び出し側の責務)。
		* false = 従来の R32G32B32_FLOAT(先頭 12B = float3 position)。
		*/
		bool snorm16Positions{ false };
	};

	struct BlasDesc final
	{
		const BlasTriangleGeometry* geometries{ nullptr };
		uint32_t geometryCount{ 0 };
		/**
		* 更新(refit)を許す。CommandContext::UpdateBlas で頂点位置だけを差し替えて作り直せる(トポロジ・頂点数・形式は不変)。
		* 毎フレーム頂点が動くもの(スキンメッシュ等)用。更新用の scratch を持ち続けるので ReleaseAccelStructScratch しないこと。
		*/
		bool allowUpdate{ false };
		/**
		* コンパクション(ビルド後に必要量だけの BLAS へ詰め直す)を許す。ビルドが圧縮後のサイズを書き、
		* Device::GetBlasCompactedSize が非 0 になったら Device::CreateCompactedBlas + CommandContext::CopyBlasCompacted で詰める。
		* allowUpdate とは併用しない(更新する BLAS は詰め直しても次の更新で使えないため)。
		*/
		bool allowCompaction{ false };
		const char8_t* debugName{ nullptr };
	};

	/**
	* BLAS のビルド/更新で、ジオメトリの頂点バッファを生成時の指定から差し替える(ジオメトリ 1 つにつき 1 件、順は BlasDesc と同じ)。
	* ping-pong する頂点バッファ(スキン済み頂点の cur/prev 等)を、BLAS を作り直さずに毎フレーム指し替えるため。
	* 形式・ストライド・頂点数は生成時のまま(位置のアドレスだけが変わる)。
	*/
	struct BlasVertexSource final
	{
		BufferHandle vertexBuffer{};
		uint64_t vertexOffsetBytes{ 0 };
	};

	struct TlasDesc final
	{
		uint32_t maxInstances{ 0 }; // ビルド時に渡せるインスタンス数の上限(結果バッファのサイズ確定用)
		const char8_t* debugName{ nullptr };
	};

	/**
	* TLAS インスタンスのフラグ(D3D12_RAYTRACING_INSTANCE_FLAGS と同じ意味)。
	* ForceOpaque / ForceNonOpaque は BLAS ジオメトリの opaque 指定をインスタンス単位で上書きする
	* (BLAS はメッシュ単位で共有し、不透明かどうかはインスタンスのマテリアルで決める、という使い方のため)。
	* レイ側の RAY_FLAG_FORCE_OPAQUE / FORCE_NON_OPAQUE はさらにこれを上書きする。
	*/
	enum class TlasInstanceFlags : uint8_t
	{
		None = 0,
		TriangleCullDisable = 1 << 0,           // 表裏カリング(RAY_FLAG_CULL_*)を無効にする
		TriangleFrontCounterClockwise = 1 << 1, // 表面を反時計回りとみなす(既定は時計回り = 表)
		ForceOpaque = 1 << 2,                   // 全ジオメトリを不透明扱い(候補を返さずハードウェアで確定)
		ForceNonOpaque = 1 << 3,                // 全ジオメトリを非不透明扱い(候補としてシェーダへ返す)
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(TlasInstanceFlags)

	/** TLAS のインスタンス(CommandContext::BuildTlas へ渡す)。 */
	struct TlasInstance final
	{
		float transform[12]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 }; // 行優先 3x4(ワールド行列の上 3 行)
		uint32_t instanceId{ 0 }; // シェーダの InstanceID()(下位 24bit)
		uint8_t mask{ 0xFF };     // RayQuery の InstanceInclusionMask と AND
		TlasInstanceFlags flags{ TlasInstanceFlags::None };
		AccelStructHandle blas{};
	};

	enum class TextureUsage : uint8_t
	{
		None = 0,
		ShaderResource = 0x01,
		RenderTarget = 0x02,
		UnorderedAccess = 0x04,
		CopySource = 0x08,
		CopyDestination = 0x10,
		DepthStencil = 0x20,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(TextureUsage)

	/**
	* GPU が書くテクスチャか(RT / 深度 / UAV)。常駐優先度 High のプールに置く対象で、ストリーミングの対象外。
	* 用途別の内訳(VideoMemoryCategory)もこの判定で分ける。
	*/
	[[nodiscard]] constexpr bool IsGpuWrittenTextureUsage(const TextureUsage usage) noexcept
	{
		return (static_cast<uint32_t>(usage)
			& static_cast<uint32_t>(TextureUsage::RenderTarget | TextureUsage::DepthStencil | TextureUsage::UnorderedAccess)) != 0;
	}

	enum class TextureDimension : uint8_t
	{
		Texture1D = 0,
		Texture2D,
		Texture3D
	};

	/** SRV ビューの次元。Default はリソースの TextureDesc から自動解決(1D/2D/2DArray/3D)。 */
	enum class TextureViewDimension : uint8_t
	{
		Default = 0,
		Texture1D,
		Texture2D,
		Texture2DArray,
		TextureCube,
		Texture3D,
	};

	/** SRV ビューの色空間。Default は TextureDesc::srgb を継承する(=TextureViewDesc{} が既定ビューを意味できる)。 */
	enum class TextureViewColorSpace : uint8_t
	{
		Default = 0,
		Linear,
		Srgb,
	};

	/**
	* SRV ビューが参照するプレーン。Default はカラー(深度フォーマットなら深度)。Stencil は
	* D32_Float_S8_Uint 等のステンシルプレーンを uint として読むビュー(シェーダは .g チャネルに値が入る)。
	* ステンシルを持たないフォーマットに Stencil を要求するのは宣言ミス(アサート)。
	*/
	enum class TextureViewAspect : uint8_t
	{
		Default = 0,
		Depth,
		Stencil,
	};

	/**
	* SRV ビューの記述。ビューは**オブジェクトではなく bindless ヒープのスロット(DescriptorIndex)**で、
	* アイデンティティは (テクスチャ, 本 desc)。Device::GetSrvIndex(handle, desc) が正規化(Default の解決)後に
	* GetOrCreate し、既定ビューと一致する要求は既定の index を返す。寿命はリソースと同一
	* (DestroyTexture の遅延解放で全ビューが回収される。個別の破棄 API は無い)。
	*/
	struct TextureViewDesc final
	{
		TextureViewDimension dimension{ TextureViewDimension::Default };
		TextureViewColorSpace colorSpace{ TextureViewColorSpace::Default };
		uint8_t baseMip{ 0 };
		uint8_t mipCount{ 0 };    // 0 = baseMip から残り全部
		uint16_t firstSlice{ 0 };
		uint16_t sliceCount{ 0 }; // 0 = firstSlice から残り全部
		TextureViewAspect aspect{ TextureViewAspect::Default };
		bool operator==(const TextureViewDesc&) const = default;
	};

	struct TextureDesc
	{
		uint32_t width{ 1 };
		uint32_t height{ 1 };
		uint16_t depthOrArraySize{ 1 };
		TextureFormat format{ TextureFormat::Undefined };
		/// テクスチャのミップマップの総数。1の場合はミップマップなし。
		uint8_t numMipLevels{ 1 };
		/// テクスチャのサンプル数。1の場合はマルチサンプリングなし。
		uint8_t numSamples{ 1 };

		TextureDimension dimension{ TextureDimension::Texture2D };
		TextureUsage usage{ TextureUsage::None };
		bool srgb{ false };

		// RenderTarget/DepthStencil使用時の最適化クリア値。
		// このクリア値以外でクリアするとハードウェアによっては遅くなる。
		float clearColor[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		float clearDepth{ 0.0f }; // Reverse-Z前提のデフォルト。
		uint8_t clearStencil{ 0 };

		static TextureDesc Create2D(uint32_t inWidth, uint32_t inHeight, TextureFormat inFormat, TextureUsage inUsage = TextureUsage::ShaderResource, uint8_t inNumMipLevels = 1, bool inSrgb = false)
		{
			TextureDesc desc{};
			desc.width = inWidth;
			desc.height = inHeight;
			desc.format = inFormat;
			desc.numMipLevels = inNumMipLevels;
			desc.dimension = TextureDimension::Texture2D;
			desc.usage = inUsage;
			desc.srgb = inSrgb;
			return desc;
		}
	};

	struct TextureCreateDesc : public TextureDesc
	{
		const char8_t* debugName{ nullptr };
	};

	/** Sampler Feedback(MinMip)マップの作成記述。 */
	struct SamplerFeedbackDesc
	{
		TextureHandle pairedTexture{};   // 対になる Texture2D(寸法・mip 数を引き継ぐ)
		uint32_t mipRegionWidth{ 4 };    // 1 要素が覆うテクセル数(2 冪・4 以上・対のテクスチャの寸法の半分以下)
		uint32_t mipRegionHeight{ 4 };
		const char8_t* debugName{ nullptr };
	};

	/** バッファ⇄テクスチャコピーにおける、バッファ側の行ピッチの整列単位。 */
	inline constexpr uint32_t TextureRowPitchAlignment = 256;
	/** バッファ⇄テクスチャコピーにおける、サブリソース(配列スライス)先頭オフセットの整列単位。 */
	inline constexpr uint32_t TexturePlacementAlignment = 512;

	/**
	* テクスチャアップロード時にCPU側が用意すべきメモリレイアウト。
	* 1 サブリソース(mip × スライス)内は「rowPitch × numRows」の行が depth 枚並び、
	* 複数スライスを 1 バッファへ並べる場合は slicePitchInBytes 間隔(512 整列)で置く。
	*/
	struct TextureUploadLayout final
	{
		uint64_t totalBytes{ 0 };
		uint32_t rowPitchInBytes{ 0 }; /// 256バイトアライン済みの1行のサイズ。
		uint32_t numRows{ 0 };
		uint64_t rowSizeInBytes{ 0 };  /// 実データの1行のサイズ(<= rowPitchInBytes)。
		uint64_t depthPitchInBytes{ 0 }; /// 3D テクスチャの深度スライス 1 枚分(= rowPitch × numRows)。
		uint64_t slicePitchInBytes{ 0 }; /// 配列スライス 1 枚分(depthPitch × depth を 512 整列)。
		uint32_t numSlices{ 1 };
	};

	/**
	* 領域 (width × height × depth) × numSlices 枚のアップロードレイアウトをフォーマット情報から計算する。
	* D3D12 の GetCopyableFootprints と同じ規則(行ピッチ 256 整列・サブリソース先頭 512 整列)なので、
	* 部分領域コピーや Null バックエンドでも同じ数値になる。
	*/
	[[nodiscard]] constexpr TextureUploadLayout ComputeTextureUploadLayout(
		TextureFormat format, uint32_t width, uint32_t height, uint32_t depth = 1, uint32_t numSlices = 1) noexcept
	{
		const TextureFormatInfo info{ GetTextureFormatInfo(format) };
		TextureUploadLayout layout{};
		layout.rowSizeInBytes = info.RowSizeInBytes(width);
		layout.rowPitchInBytes = static_cast<uint32_t>(Math::AlignUp(layout.rowSizeInBytes, uint64_t{ TextureRowPitchAlignment }));
		layout.numRows = info.NumRows(height);
		layout.depthPitchInBytes = static_cast<uint64_t>(layout.rowPitchInBytes) * layout.numRows;
		const uint64_t subresourceBytes{ layout.depthPitchInBytes * (depth > 0 ? depth : 1) };
		layout.slicePitchInBytes = Math::AlignUp(subresourceBytes, uint64_t{ TexturePlacementAlignment });
		layout.numSlices = numSlices > 0 ? numSlices : 1;
		layout.totalBytes = layout.slicePitchInBytes * (layout.numSlices - 1) + subresourceBytes;
		return layout;
	}

	/**
	* テクスチャの部分領域(コピー元/先)。1 つの mip の、連続する配列スライス列の、直方体領域を指す。
	* 規約は他の RHI 記述と同じ「0 = 残り全部」: sliceCount 0 = firstSlice から末尾まで、
	* width/height/depth 0 = オフセットから mip 端まで。既定値 {} は mip 0 / 全スライス / 全域。
	* ブロック圧縮フォーマットではオフセットはブロック境界(4 の倍数)に置くこと。
	*
	* 由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の TextureCopyDesc
	* (mip / スライス範囲 / offset / extent を 1 記述にまとめ、0 を「残り」と読む規約)。
	*/
	struct TextureCopyRegion final
	{
		uint8_t mipLevel{ 0 };
		uint16_t firstSlice{ 0 };
		uint16_t sliceCount{ 0 }; // 0 = firstSlice から残り全部(3D テクスチャは常に 1)
		uint32_t x{ 0 };
		uint32_t y{ 0 };
		uint32_t z{ 0 };          // 3D テクスチャの深度オフセット
		uint32_t width{ 0 };      // 0 = x から mip 端まで
		uint32_t height{ 0 };     // 0 = y から mip 端まで
		uint32_t depth{ 0 };      // 0 = z から mip 端まで(2D は 1)
	};

	/** TextureCopyRegion の「0 = 残り」を TextureDesc で解決した具体値。 */
	struct ResolvedTextureCopyRegion final
	{
		uint32_t mipLevel{ 0 };
		uint32_t firstSlice{ 0 };
		uint32_t sliceCount{ 1 };
		uint32_t x{ 0 };
		uint32_t y{ 0 };
		uint32_t z{ 0 };
		uint32_t width{ 1 };
		uint32_t height{ 1 };
		uint32_t depth{ 1 };
	};

	/** 1 mip の寸法(width × height × depth)と配列スライス数。3D は depth が mip で縮み、スライスは 1。 */
	struct TextureMipExtent final
	{
		uint32_t width{ 1 };
		uint32_t height{ 1 };
		uint32_t depth{ 1 };
		uint32_t arraySize{ 1 };
	};

	/** 指定 mip の寸法(0 にならないよう 1 でクランプ)。コピー領域の解決/検証/全域判定の唯一の計算箇所。 */
	[[nodiscard]] constexpr TextureMipExtent GetTextureMipExtent(const TextureDesc& desc, uint32_t mipLevel) noexcept
	{
		const bool is3D{ desc.dimension == TextureDimension::Texture3D };
		return TextureMipExtent
		{
			.width = (std::max)(1u, desc.width >> mipLevel),
			.height = (std::max)(1u, desc.height >> mipLevel),
			.depth = is3D ? (std::max)(1u, static_cast<uint32_t>(desc.depthOrArraySize) >> mipLevel) : 1u,
			.arraySize = is3D ? 1u : static_cast<uint32_t>(desc.depthOrArraySize)
		};
	}

	[[nodiscard]] constexpr ResolvedTextureCopyRegion ResolveTextureCopyRegion(const TextureDesc& desc, const TextureCopyRegion& region) noexcept
	{
		const bool is3D{ desc.dimension == TextureDimension::Texture3D };
		const TextureMipExtent mip{ GetTextureMipExtent(desc, region.mipLevel) };

		ResolvedTextureCopyRegion resolved{};
		resolved.mipLevel = region.mipLevel;
		resolved.firstSlice = is3D ? 0u : region.firstSlice;
		resolved.sliceCount = is3D ? 1u : (region.sliceCount != 0 ? region.sliceCount : mip.arraySize - resolved.firstSlice);
		resolved.x = region.x;
		resolved.y = region.y;
		resolved.z = is3D ? region.z : 0u;
		resolved.width = region.width != 0 ? region.width : mip.width - region.x;
		resolved.height = region.height != 0 ? region.height : mip.height - region.y;
		resolved.depth = is3D ? (region.depth != 0 ? region.depth : mip.depth - resolved.z) : 1u;
		return resolved;
	}

	/** 解決済み領域が対象 mip の全域(全スライス・全ピクセル・全深度)を覆うか(= コピーが全上書きになる)。 */
	[[nodiscard]] constexpr bool CoversWholeMip(const TextureDesc& desc, const ResolvedTextureCopyRegion& region) noexcept
	{
		const TextureMipExtent mip{ GetTextureMipExtent(desc, region.mipLevel) };
		return region.x == 0 && region.y == 0 && region.z == 0
			&& region.width == mip.width && region.height == mip.height && region.depth == mip.depth
			&& region.firstSlice == 0 && region.sliceCount == mip.arraySize;
	}

	//----------------------------------------------------------------------
	// パイプライン
	//----------------------------------------------------------------------

	enum class CompareOp : uint8_t
	{
		Never = 0,
		Less,
		Equal,
		LessEqual,
		Greater,
		NotEqual,
		GreaterEqual,
		Always
	};

	enum class CullMode : uint8_t
	{
		None = 0,
		Front,
		Back
	};

	enum class BlendFactor : uint8_t
	{
		Zero = 0,
		One,
		SrcColor,
		InvSrcColor,
		SrcAlpha,
		InvSrcAlpha,
		DstColor,
		InvDstColor,
		DstAlpha,
		InvDstAlpha
	};

	enum class BlendOp : uint8_t
	{
		Add = 0,
		Subtract,
		ReverseSubtract,
		Min,
		Max
	};

	struct RasterDesc final
	{
		CullMode cullMode{ CullMode::Back };
		bool frontCounterClockwise{ true };
		bool wireframe{ false };
		/** false でシャドウパンケーキング(near より手前のジオメトリを clip せず depth clamp する)。 */
		bool depthClipEnable{ true };
		int32_t depthBias{ 0 };
		float depthBiasClamp{ 0.0f };
		float slopeScaledDepthBias{ 0.0f };
	};

	enum class StencilOp : uint8_t
	{
		Keep = 0,
		Zero,
		Replace,        // 参照値(CommandContext::SetStencilReference)で置き換える
		IncrementClamp,
		DecrementClamp,
		Invert,
		IncrementWrap,
		DecrementWrap,
	};

	/** 片面分のステンシル動作。参照値は PSO に焼かず CommandContext::SetStencilReference で動的に与える。 */
	struct StencilFaceDesc final
	{
		CompareOp compareOp{ CompareOp::Always };
		StencilOp failOp{ StencilOp::Keep };      // ステンシルテスト失敗
		StencilOp passOp{ StencilOp::Keep };      // ステンシル・深度とも合格
		StencilOp depthFailOp{ StencilOp::Keep }; // ステンシル合格・深度失敗
	};

	struct DepthStencilDesc final
	{
		bool depthTestEnable{ false };
		bool depthWriteEnable{ false };
		CompareOp depthCompareOp{ CompareOp::Always };

		/** ステンシルテスト。有効にする PSO の depthFormat はステンシルを持つこと(IsStencilFormat)。 */
		bool stencilTestEnable{ false };
		uint8_t stencilReadMask{ 0xFF };
		uint8_t stencilWriteMask{ 0xFF };
		StencilFaceDesc frontFace{};
		StencilFaceDesc backFace{};
	};

	struct RenderTargetBlendDesc final
	{
		bool blendEnable{ false };
		BlendFactor srcColor{ BlendFactor::One };
		BlendFactor dstColor{ BlendFactor::Zero };
		BlendOp colorOp{ BlendOp::Add };
		BlendFactor srcAlpha{ BlendFactor::One };
		BlendFactor dstAlpha{ BlendFactor::Zero };
		BlendOp alphaOp{ BlendOp::Add };
		uint8_t writeMask{ 0xF };
	};

	/**
	* グラフィックスパイプラインの完全な記述。
	* InputLayoutは存在しない(vertex pullingが標準)。ルートシグネチャはグローバルに1つだけ。
	*/
	struct GraphicsPipelineDesc final
	{
		zen::Span<const std::byte> vertexShader{};
		zen::Span<const std::byte> pixelShader{};

		PrimitiveTopology topology{ PrimitiveTopology::TriangleList };
		RasterDesc raster{};
		DepthStencilDesc depthStencil{};
		RenderTargetBlendDesc blend[MaxColorAttachments]{};

		uint32_t numColorTargets{ 0 };
		TextureFormat colorFormats[MaxColorAttachments]{};
		bool colorSrgb[MaxColorAttachments]{};
		TextureFormat depthFormat{ TextureFormat::Undefined };
		uint8_t numSamples{ 1 };

		const char8_t* debugName{ nullptr };
	};

	/**
	* メッシュシェーダパイプラインの記述。
	*
	* GraphicsPipelineDesc との違いは入口だけ: 頂点ステージの代わりに **メッシュシェーダ**(任意で
	* アンプリフィケーションシェーダ)が幾何を生成する。**topology を持たない** —— 出力トポロジは
	* メッシュシェーダ自身が `[outputtopology(...)]` で宣言するため、IA の設定自体が存在しない。
	*/
	struct MeshPipelineDesc final
	{
		zen::Span<const std::byte> amplificationShader{}; // 任意(空 = MS 直起動)
		zen::Span<const std::byte> meshShader{};
		zen::Span<const std::byte> pixelShader{};

		RasterDesc raster{};
		DepthStencilDesc depthStencil{};
		RenderTargetBlendDesc blend[MaxColorAttachments]{};

		uint32_t numColorTargets{ 0 };
		TextureFormat colorFormats[MaxColorAttachments]{};
		bool colorSrgb[MaxColorAttachments]{};
		TextureFormat depthFormat{ TextureFormat::Undefined };
		uint8_t numSamples{ 1 };

		const char8_t* debugName{ nullptr };
	};

	struct ComputePipelineDesc final
	{
		zen::Span<const std::byte> computeShader{};
		const char8_t* debugName{ nullptr };
	};

	//----------------------------------------------------------------------
	// レンダリング(RenderPass/FrameBufferオブジェクトは存在しない)
	//----------------------------------------------------------------------

	/** LoadOpとStoreOpをまとめたもの。 */
	enum class RenderTargetAction : uint8_t
	{
		DontLoad_DontStore = 0, // 読み込みも書き込みも行わない。GPUが最適化できるようにするためのオプション。
		DontLoad_Store,         // 旧内容を読まず(クリアもせず)全上書きして保存する(フルスクリーンコピー等)。
		Clear_Store,
		Load_Store,
		Clear_DontStore,
		Load_DontStore,
		Clear_Resolve,
		Load_Resolve,
	};

	enum class DepthStencilTargetAction : uint8_t
	{
		DontLoad_DontStore = 0,
		DontLoad_Store, // 旧深度を読まず(クリアもせず)全上書きして保存する
		Clear_Store,
		Load_Store,
		Clear_DontStore,
		Load_DontStore,
	};

	/**
	* dynamic rendering形式のアタッチメント記述。BeginRenderingに値渡しする。
	* ビューポート/シザーはアタッチメント全域が自動設定される(必要なら上書きする)。
	*/
	struct RenderingInfo final
	{
		struct ColorAttachment final
		{
			TextureHandle texture{};
			uint8_t mipLevel{ 0 };
			uint16_t firstSlice{ 0 };
			uint16_t sliceCount{ 0 }; // 0 = firstSlice から残り全部(既定 = 全 slice。cube 面は slice 指定)
			RenderTargetAction action{ RenderTargetAction::DontLoad_DontStore };
			LinearColor clearColor{};
		};

		struct DepthStencilAttachment final
		{
			TextureHandle texture{};
			uint8_t mipLevel{ 0 };
			uint16_t firstSlice{ 0 };
			uint16_t sliceCount{ 0 }; // 0 = firstSlice から残り全部
			DepthStencilTargetAction depthAction{ DepthStencilTargetAction::DontLoad_DontStore };
			float clearDepth{ 0.0f };
			uint8_t clearStencil{ 0 };
			/** 読み取り専用 DSV でバインドする(深度/ステンシルテストのみ。クリア/書き込み不可。状態は DsvRead と整合)。 */
			bool readOnly{ false };
			/** ステンシルプレーンの load/store(深度とは独立)。ステンシルを持たないフォーマットでは無視される。 */
			DepthStencilTargetAction stencilAction{ DepthStencilTargetAction::DontLoad_DontStore };
		};

		ColorAttachment colorAttachments[MaxColorAttachments]{};
		uint32_t numColorAttachments{ 0 };
		DepthStencilAttachment depthStencil{};
	};

	struct Viewport final
	{
		float x{ 0.0f };
		float y{ 0.0f };
		float width{ 0.0f };
		float height{ 0.0f };
		float minDepth{ 0.0f };
		float maxDepth{ 1.0f };
	};

	struct ScissorRect final
	{
		int32_t left{ 0 };
		int32_t top{ 0 };
		int32_t right{ 0 };
		int32_t bottom{ 0 };
	};

	//----------------------------------------------------------------------
	// 同期
	//----------------------------------------------------------------------

	/**
	* Submitが返すGPUタイムラインの一点。
	* CPU待機(Device::WaitCpu)、GPU間待機(CommandQueue::WaitGpu)の両方に使える。
	*/
	struct SyncPoint final
	{
		CommandQueueType queue{ CommandQueueType::Graphics };
		uint64_t fenceValue{ 0 };

		[[nodiscard]] constexpr bool IsValid() const noexcept { return fenceValue != 0; }
	};

	//----------------------------------------------------------------------
	// その他
	//----------------------------------------------------------------------

	/** フレームリング式リニアアロケータからの割り当て。寿命は当該フレームのGPU完了まで。 */
	struct TransientAllocation final
	{
		void* cpuAddress{ nullptr };
		GpuVirtualAddress gpuAddress{ 0 };

		/** 割り当て元チャンク全体を見るraw SRV(ByteAddressBuffer)のbindlessインデックス。 */
		uint32_t srvIndex{ InvalidBindlessIndex };
		/** チャンク先頭からこの割り当てまでのオフセット。シェーダはsrvIndex+これで読む。 */
		uint32_t offsetInBytes{ 0 };
		/**
		* 割り当て元チャンクのバッファハンドル(コピー元として `CopyBufferToTexture(tex, region, buffer, offsetInBytes)`
		* 等に渡せる。テクスチャコピーに使うなら確保時に alignment=TexturePlacementAlignment(512) を指定する)。
		* Null バックエンドでは無効ハンドル(コピーは no-op)。
		*/
		BufferHandle buffer{};
	};

	/**
	* 型付きトランジェント配列。CPU 側は T* で書き、GPU 側は VA(root CBV / 構造体アドレス)か
	* srvIndex+offset(ByteAddressBuffer)で読む。TransientAllocation の void* を利用側で毎回キャストする
	* 定型を無くすための薄い皮で、寿命・整列の契約は TransientAllocation と同一。
	*
	* 由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の GpuCpuRange<T>
	* (CPU アドレスと GPU アドレスを同じ T* 型で対にする)。Zen は D3D12(DXIL)が 64bit ポインタを
	* 持たないため GPU 側は VA + bindless index のまま、CPU 側だけ型付けする。
	*/
	template<typename T>
	struct TTransientArray final
	{
		static_assert(std::is_trivially_copyable_v<T>, "Transient arrays hold GPU-visible POD data.");

		T* cpu{ nullptr };
		GpuVirtualAddress gpu{ 0 };
		uint32_t srvIndex{ InvalidBindlessIndex };
		uint32_t offsetInBytes{ 0 };
		uint32_t count{ 0 };
		BufferHandle buffer{}; // 割り当て元チャンク(コピー元用。TransientAllocation::buffer と同じ)

		[[nodiscard]] constexpr bool IsValid() const noexcept { return cpu != nullptr; }
		[[nodiscard]] constexpr uint64_t SizeInBytes() const noexcept { return static_cast<uint64_t>(count) * sizeof(T); }
		[[nodiscard]] T& operator[](uint32_t index) const noexcept { return cpu[index]; }
		[[nodiscard]] constexpr GpuVirtualAddress GpuAddressOf(uint32_t index) const noexcept { return gpu + static_cast<uint64_t>(index) * sizeof(T); }

		/** 同じ範囲を型無しの TransientAllocation として見る(既存 API へ渡す用)。 */
		[[nodiscard]] constexpr TransientAllocation AsAllocation() const noexcept
		{
			return TransientAllocation{ .cpuAddress = cpu, .gpuAddress = gpu, .srvIndex = srvIndex, .offsetInBytes = offsetInBytes, .buffer = buffer };
		}
	};

	/**
	* Device::AllocateTransient の型付き版。count 個の T を確保して TTransientArray<T> で返す。
	* alignment 既定 16 は構造体配列(ByteAddressBuffer / StructuredBuffer 読み)用。root CBV に使うなら 256 を渡す。
	*/
	template<typename T, typename DeviceT>
	[[nodiscard]] TTransientArray<T> AllocateTransientArray(DeviceT& device, uint32_t count, uint64_t alignment = 16)
	{
		static_assert(alignof(T) <= 256, "Element alignment exceeds the transient allocator granularity.");
		const uint64_t effectiveAlignment{ alignment > alignof(T) ? alignment : static_cast<uint64_t>(alignof(T)) };
		const TransientAllocation allocation{ device.AllocateTransient(static_cast<uint64_t>(count) * sizeof(T), effectiveAlignment) };
		return TTransientArray<T>
		{
			.cpu = static_cast<T*>(allocation.cpuAddress),
			.gpu = allocation.gpuAddress,
			.srvIndex = allocation.srvIndex,
			.offsetInBytes = allocation.offsetInBytes,
			.count = count,
			.buffer = allocation.buffer
		};
	}

	/**
	* 「現時点までに投入済みの全キューの GPU 作業」が完了した後に呼ばれるコールバック。
	* Device::DeferUntilRetired に渡す。呼び出しはフレーム境界(BeginFrame)または WaitIdle の中で、
	* 資源所有スレッド上で行われる。RHI ハンドルの破棄は各 Destroy* が内部で遅延するのでこれは不要で、
	* RHI の外にある資源(サブアロケータのブロック、CPU 側リング、外部 SDK オブジェクト等)の回収を
	* GPU 完了へ揃えるためのもの。
	*
	* 由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の DeleteQueue
	* (タイムライン値 + 固定長インプレース格納のコールバックで任意の後始末を GPU 完了に揃える)。
	* Zen はキュー別フェンス値で完了判定し、コールバックは InplaceFunction(ヒープ確保なし)で持つ。
	*/
	using GpuRetireCallback = InplaceFunction<void(), 64>;

	struct SwapChainDesc final
	{
		uint32_t width{};
		uint32_t height{};
		uint32_t numBackBuffers{ 3 };
		TextureFormat format{ TextureFormat::B8G8R8A8_Unorm };
		void* windowHandle{ nullptr };
		/**
		* FRAME_LATENCY_WAITABLE を使うか。フレームペーシングのゲートは**プロセスで 1 本**が原則
		* (複数 swapchain がそれぞれ Wait するとペーシングが直列化する)。メインウィンドウのみ true、
		* プレビュー等の追加ウィンドウは false(WaitForFrameLatency は no-op になる)。
		*/
		bool waitable{ true };
	};

	/**
	* スワップチェーンの出力色空間(= バックバッファの形式との組)。Docs/Design/HdrOutput.md §2。
	*  - Srgb  : SwapChainDesc::format(既定 B8G8R8A8_Unorm。R10G10B10A2_Unorm も可 = SwapChain::SetSdrFormat)+ sRGB(G22_NONE_P709)
	*  - ScRgb : R16G16B16A16_Float + scRGB(G10_NONE_P709。リニア Rec.709・1.0 = 80 nits・範囲外も可)
	*  - Hdr10 : R10G10B10A2_Unorm + ST 2084 / Rec.2020(G2084_NONE_P2020)
	*/
	enum class SwapChainColorSpace : uint8_t
	{
		Srgb,
		ScRgb,
		Hdr10,
	};

	/** SDR(Srgb)のバックバッファに使える形式か。8 bit(B8G8R8A8)と 10 bit(R10G10B10A2)。どちらも符号化はシェーダ(sRGB の形式ではない)。 */
	[[nodiscard]] constexpr bool IsSdrSwapChainFormat(const TextureFormat format) noexcept
	{
		return format == TextureFormat::B8G8R8A8_Unorm || format == TextureFormat::R10G10B10A2_Unorm;
	}

	/**
	* 窓が(主に)載っているディスプレイの性質。SwapChain::RefreshDisplayInfo が更新する。値が取れない項目は 0。
	* hdrEnabled = OS の HDR がそのディスプレイで有効(DXGI の出力色空間が G2084_NONE_P2020)。
	*/
	struct DisplayInfo final
	{
		bool valid{ false };
		bool hdrEnabled{ false };
		float minLuminanceNits{ 0.0f };
		float maxLuminanceNits{ 0.0f };
		float maxFullFrameLuminanceNits{ 0.0f };
		float sdrWhiteNits{ 0.0f }; // OS の「SDR コンテンツの明るさ」(HDR 有効時の SDR の白)。0 = 不明

		[[nodiscard]] bool operator==(const DisplayInfo&) const noexcept = default;
	};

	//----------------------------------------------------------------------
	// グローバルルートシグネチャ記述
	//----------------------------------------------------------------------

	enum class StaticSamplerFilter : uint8_t
	{
		Point,
		Linear,
		Aniso,             // MaxAnisotropy = 16
		ComparisonLinear,  // 比較サンプラ(LessEqual固定)。min/mag=Linear, mip=Point
	};

	enum class StaticSamplerAddress : uint8_t
	{
		Clamp,
		Wrap,
		Mirror,
		BorderWhite,  // Border(不透明白)。範囲外を白にフォールバックさせる用途
	};

	/** ルートシグネチャに焼き込む静的サンプラー1本の記述。 */
	struct StaticSamplerDesc final
	{
		uint32_t shaderRegister{ 0 };  // sN
		StaticSamplerFilter filter{ StaticSamplerFilter::Linear };
		StaticSamplerAddress address{ StaticSamplerAddress::Clamp };
	};

	//----------------------------------------------------------------------
	// 動的サンプラ(bindless サンプラヒープ)
	//----------------------------------------------------------------------

	enum class SamplerFilter : uint8_t
	{
		Point = 0,
		Linear,
	};

	enum class SamplerAddressMode : uint8_t
	{
		Wrap = 0,
		Mirror,
		Clamp,
		Border,     // 範囲外は borderColor
		MirrorOnce, // 一度だけ鏡映してからクランプ
	};

	enum class SamplerBorderColor : uint8_t
	{
		TransparentBlack = 0,
		OpaqueBlack,
		OpaqueWhite,
	};

	/**
	* 動的サンプラの記述。Device::CreateSampler で bindless サンプラヒープに 1 スロット書き込み、
	* シェーダは SamplerDescriptorHeap[Device::GetSamplerIndex(handle)] で引く。
	* 静的サンプラ(StaticSamplerDesc)で表せる定番の組み合わせはそちらを使うこと(ルート焼き込みで速い)。
	*
	* 由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の SamplerDesc /
	* write_sampler_descriptor()(アプリ所有のサンプラ記述子ヒープへスロット単位で書き、シェーダへは
	* 32bit index を渡す)。Zen ではヒープを RHI が所有するので、スロットはハンドルで貸し出す。
	*/
	struct SamplerDesc final
	{
		SamplerFilter minFilter{ SamplerFilter::Linear };
		SamplerFilter magFilter{ SamplerFilter::Linear };
		SamplerFilter mipFilter{ SamplerFilter::Linear };
		SamplerAddressMode addressU{ SamplerAddressMode::Wrap };
		SamplerAddressMode addressV{ SamplerAddressMode::Wrap };
		SamplerAddressMode addressW{ SamplerAddressMode::Wrap };
		/** 2 以上で異方性フィルタ(min/mag/mip の指定は無視される)。上限 16。 */
		uint8_t maxAnisotropy{ 1 };
		/** 比較サンプラ(SampleCmp 用)。 */
		bool compareEnable{ false };
		CompareOp compareOp{ CompareOp::LessEqual };
		SamplerBorderColor borderColor{ SamplerBorderColor::TransparentBlack };
		float mipLodBias{ 0.0f };
		float minLod{ 0.0f };
		float maxLod{ 3.402823466e+38f }; // FLT_MAX = LOD 制限なし
		const char8_t* debugName{ nullptr }; // 統計/デバッグ表示用(バックエンドオブジェクトは無いので名前は付かない)
	};

	/**
	* グローバルルートシグネチャの構成。レイアウトは固定形:
	*   [0]      : 32bit ルート定数 × pushConstantDwords(b0)
	*   [1..N]   : ルート CBV × rootCbvCount(b1..bN)
	* SRV/UAV はディスクリプタテーブルを持たず bindless ヒープ直インデックスのみ。
	* 何を何DWORD/何本使うかはレンダラのポリシーであり、RHI は記述どおりに生成する機構に徹する。
	* staticSamplers の参照先は CreateDevice 呼び出し中だけ生きていればよい。
	*/
	struct GlobalRootSignatureDesc final
	{
		uint32_t pushConstantDwords{ 0 };
		uint32_t rootCbvCount{ 0 };
		Span<const StaticSamplerDesc> staticSamplers{};
	};

	/** GPU のベンダー(PCI ベンダー ID から)。 */
	enum class GpuVendor : uint8_t
	{
		Unknown = 0,
		Nvidia,    // 0x10DE
		Amd,       // 0x1002
		Intel,     // 0x8086
		Microsoft, // 0x1414(WARP 等のソフトウェア)
		Qualcomm,  // 0x5143
	};

	[[nodiscard]] constexpr GpuVendor GpuVendorFromId(uint32_t vendorId) noexcept
	{
		switch (vendorId)
		{
		case 0x10DE: return GpuVendor::Nvidia;
		case 0x1002: return GpuVendor::Amd;
		case 0x8086: return GpuVendor::Intel;
		case 0x1414: return GpuVendor::Microsoft;
		case 0x5143: return GpuVendor::Qualcomm;
		default: return GpuVendor::Unknown;
		}
	}

	[[nodiscard]] constexpr const char8_t* GetGpuVendorName(GpuVendor vendor) noexcept
	{
		switch (vendor)
		{
		case GpuVendor::Nvidia: return u8"NVIDIA";
		case GpuVendor::Amd: return u8"AMD";
		case GpuVendor::Intel: return u8"Intel";
		case GpuVendor::Microsoft: return u8"Microsoft";
		case GpuVendor::Qualcomm: return u8"Qualcomm";
		case GpuVendor::Unknown: break;
		}
		return u8"Unknown";
	}

	/**
	* デバイスを作ったアダプタ(GPU)の情報(Device::GetAdapterInfo)。不具合報告・GPU ごとの差の切り分け・
	* ドライバ更新の検出(将来の PSO キャッシュの無効化)に使う。
	*/
	struct AdapterInfo final
	{
		char8_t name[128]{};      // アダプタ名(UTF-8。DXGI の Description)
		GpuVendor vendor{ GpuVendor::Unknown };
		uint32_t vendorId{ 0 };
		uint32_t deviceId{ 0 };
		uint32_t subSystemId{ 0 };
		uint32_t revision{ 0 };
		/** ユーザーモードドライバの版数(Windows の表記 a.b.c.d)。すべて 0 = 取得できなかった。 */
		uint16_t driverVersion[4]{};
		uint64_t dedicatedVideoMemoryBytes{ 0 };
		uint64_t dedicatedSystemMemoryBytes{ 0 };
		uint64_t sharedSystemMemoryBytes{ 0 };

		[[nodiscard]] constexpr bool HasDriverVersion() const noexcept
		{
			return driverVersion[0] != 0 || driverVersion[1] != 0 || driverVersion[2] != 0 || driverVersion[3] != 0;
		}
		/**
		* NVIDIA がユーザー向けに表示する版数 ×100(例: Windows の 32.0.15.7602 → 57602 = 「576.02」)。
		* 3 番目の下 1 桁と 4 番目をつないだもの。NVIDIA 以外・版数不明は 0。
		*/
		[[nodiscard]] constexpr uint32_t NvidiaDisplayVersionTimes100() const noexcept
		{
			return (vendor == GpuVendor::Nvidia && HasDriverVersion())
				? static_cast<uint32_t>(driverVersion[2] % 10) * 10000u + driverVersion[3] : 0u;
		}
	};

	struct DeviceDesc final
	{
		ValidationLevel validationLevel{ ValidationLevel::Disabled };

		/** GPUプロファイラのバックエンド。呼び出し側(EngineLoop)が起動引数から決めて渡す。 */
		GpuProfilerBackend gpuProfilerBackend{ GpuProfilerBackend::None };

		/** グローバルルートシグネチャの構成(必須)。正典はZnRenderCore/ShaderConstantSlot.h。 */
		GlobalRootSignatureDesc rootSignature{};

		/**
		* PSO バイナリの保存先(Docs/Design/PipelineLibrary.md)。null のときは SetDefaultPipelineLibraryStore で登録した
		* プロセス既定(未登録なら無し)。既定があっても使いたくないデバイスは disablePipelineLibrary = true
		* (「無効」と「既定を使う」を null で兼ねない)。
		*/
		PipelineLibraryStore* pipelineLibraryStore{ nullptr };
		bool disablePipelineLibrary{ false };
	};
}
