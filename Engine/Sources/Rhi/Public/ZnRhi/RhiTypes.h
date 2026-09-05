#pragma once
#include <ZnCore/Misc/EnumBitFlags.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <cstddef>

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
	using BufferHandle = THandle<struct BufferHandleTag>;
	using PipelineHandle = THandle<struct PipelineHandleTag>;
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

	enum class ValidationLevel : uint8_t
	{
		Full,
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

	[[nodiscard]] constexpr bool IsDepthFormat(TextureFormat format) noexcept
	{
		return format == TextureFormat::D16_Unorm
			|| format == TextureFormat::D32_Float
			|| format == TextureFormat::D32_Float_S8_Uint;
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
		GenericRead, // 複数種の読み取り併用(例: readOnly depth + SRV)。D3D12 の GENERIC_READ に対応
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
	};

	/**
	* このアクセスがコンピュートキューで実行可能かどうか。
	* 非同期コンピュートのパスはこれを満たすアクセスしか宣言できない
	* (Rtv/Dsv/SrvPixel等への遷移はグラフィックスキュー側で行う必要がある)。
	*/
	[[nodiscard]] constexpr bool IsComputeQueueCompatible(PipelineAccess access) noexcept
	{
		constexpr uint32_t computeCompatibleMask
		{
			static_cast<uint32_t>(PipelineAccess::SrvCompute)
			| static_cast<uint32_t>(PipelineAccess::UavCompute)
			| static_cast<uint32_t>(PipelineAccess::CopySrc)
			| static_cast<uint32_t>(PipelineAccess::CopyDst)
			| static_cast<uint32_t>(PipelineAccess::IndirectArgs)
		};
		return (static_cast<uint32_t>(access) & ~computeCompatibleMask) == 0;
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
		const char8_t* debugName{ nullptr };
	};

	struct TlasDesc final
	{
		uint32_t maxInstances{ 0 }; // ビルド時に渡せるインスタンス数の上限(結果バッファのサイズ確定用)
		const char8_t* debugName{ nullptr };
	};

	/** TLAS のインスタンス(CommandContext::BuildTlas へ渡す)。 */
	struct TlasInstance final
	{
		float transform[12]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 }; // 行優先 3x4(ワールド行列の上 3 行)
		uint32_t instanceId{ 0 }; // シェーダの InstanceID()(下位 24bit)
		uint8_t mask{ 0xFF };     // RayQuery の InstanceInclusionMask と AND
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

	/** テクスチャアップロード時にCPU側が用意すべきメモリレイアウト。 */
	struct TextureUploadLayout final
	{
		uint64_t totalBytes{ 0 };
		uint32_t rowPitchInBytes{ 0 }; /// 256バイトアライン済みの1行のサイズ。
		uint32_t numRows{ 0 };
		uint64_t rowSizeInBytes{ 0 };  /// 実データの1行のサイズ(<= rowPitchInBytes)。
	};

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

	struct DepthStencilDesc final
	{
		bool depthTestEnable{ false };
		bool depthWriteEnable{ false };
		CompareOp depthCompareOp{ CompareOp::Always };
		// @TODO: ステンシルが必要になったら追加する。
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
			/** 読み取り専用 DSV でバインドする(深度テストのみ。クリア/書き込み不可。状態は DsvRead と整合)。 */
			bool readOnly{ false };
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
	};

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

	struct DeviceDesc final
	{
		ValidationLevel validationLevel{ ValidationLevel::Disabled };

		/** GPUプロファイラのバックエンド。呼び出し側(EngineLoop)が起動引数から決めて渡す。 */
		GpuProfilerBackend gpuProfilerBackend{ GpuProfilerBackend::None };

		/** グローバルルートシグネチャの構成(必須)。正典はZnRenderCore/ShaderConstantSlot.h。 */
		GlobalRootSignatureDesc rootSignature{};
	};
}
