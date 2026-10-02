#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Strings/StringCast.h>
#include <d3d12.h>
#include <dxgi1_6.h>

/**
* RHIの型からD3D12の型への変換ヘルパー。Rhiモジュール内部専用。
*/
namespace zen::rhi::d3d12
{
	/** デバッグ名を設定する。DRED/PIX/デバッグレイヤーのレポートに表示される。 */
	inline void SetDebugObjectName(ID3D12Object* object, const char8_t* name)
	{
		if (!object || !name)
		{
			return;
		}
		const TStringCast<wchar_t> wideName{ StrCast<wchar_t>(name) };
		if (wideName.IsValid())
		{
			object->SetName(wideName.Get());
		}
	}
	//----------------------------------------------------------------------
	// フォーマット
	//----------------------------------------------------------------------

	struct FormatMapping final
	{
		DXGI_FORMAT resource;  /// リソース確保に使うフォーマット(深度はTypeless)。
		DXGI_FORMAT srv;       /// SRV用。
		DXGI_FORMAT rtvOrDsv;  /// RTVまたはDSV用。
		DXGI_FORMAT srgb;      /// sRGB版(無い場合はsrvと同じ)。
	};

	inline constexpr FormatMapping FormatTable[]
	{
		// resource                          srv                                rtvOrDsv                        srgb
		{ DXGI_FORMAT_UNKNOWN,               DXGI_FORMAT_UNKNOWN,               DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_UNKNOWN },               // Undefined
		{ DXGI_FORMAT_R8_UNORM,              DXGI_FORMAT_R8_UNORM,              DXGI_FORMAT_R8_UNORM,           DXGI_FORMAT_R8_UNORM },              // R8_Unorm
		{ DXGI_FORMAT_R8_UINT,               DXGI_FORMAT_R8_UINT,               DXGI_FORMAT_R8_UINT,            DXGI_FORMAT_R8_UINT },               // R8_Uint
		{ DXGI_FORMAT_R8_SINT,               DXGI_FORMAT_R8_SINT,               DXGI_FORMAT_R8_SINT,            DXGI_FORMAT_R8_SINT },               // R8_Sint
		{ DXGI_FORMAT_R16_UINT,              DXGI_FORMAT_R16_UINT,              DXGI_FORMAT_R16_UINT,           DXGI_FORMAT_R16_UINT },              // R16_Uint
		{ DXGI_FORMAT_R16_SINT,              DXGI_FORMAT_R16_SINT,              DXGI_FORMAT_R16_SINT,           DXGI_FORMAT_R16_SINT },              // R16_Sint
		{ DXGI_FORMAT_R16_FLOAT,             DXGI_FORMAT_R16_FLOAT,             DXGI_FORMAT_R16_FLOAT,          DXGI_FORMAT_R16_FLOAT },             // R16_Float
		{ DXGI_FORMAT_R8G8_UNORM,            DXGI_FORMAT_R8G8_UNORM,            DXGI_FORMAT_R8G8_UNORM,         DXGI_FORMAT_R8G8_UNORM },            // R8G8_Unorm
		{ DXGI_FORMAT_R8G8_UINT,             DXGI_FORMAT_R8G8_UINT,             DXGI_FORMAT_R8G8_UINT,          DXGI_FORMAT_R8G8_UINT },             // R8G8_Uint
		{ DXGI_FORMAT_R32_UINT,              DXGI_FORMAT_R32_UINT,              DXGI_FORMAT_R32_UINT,           DXGI_FORMAT_R32_UINT },              // R32_Uint
		{ DXGI_FORMAT_R32_SINT,              DXGI_FORMAT_R32_SINT,              DXGI_FORMAT_R32_SINT,           DXGI_FORMAT_R32_SINT },              // R32_Sint
		{ DXGI_FORMAT_R32_FLOAT,             DXGI_FORMAT_R32_FLOAT,             DXGI_FORMAT_R32_FLOAT,          DXGI_FORMAT_R32_FLOAT },             // R32_Float
		{ DXGI_FORMAT_R16G16_UINT,           DXGI_FORMAT_R16G16_UINT,           DXGI_FORMAT_R16G16_UINT,        DXGI_FORMAT_R16G16_UINT },           // R16G16_Uint
		{ DXGI_FORMAT_R16G16_SINT,           DXGI_FORMAT_R16G16_SINT,           DXGI_FORMAT_R16G16_SINT,        DXGI_FORMAT_R16G16_SINT },           // R16G16_Sint
		{ DXGI_FORMAT_R16G16_FLOAT,          DXGI_FORMAT_R16G16_FLOAT,          DXGI_FORMAT_R16G16_FLOAT,       DXGI_FORMAT_R16G16_FLOAT },          // R16G16_Float
		{ DXGI_FORMAT_R8G8B8A8_UNORM,        DXGI_FORMAT_R8G8B8A8_UNORM,        DXGI_FORMAT_R8G8B8A8_UNORM,     DXGI_FORMAT_R8G8B8A8_UNORM_SRGB },   // R8G8B8A8_Unorm
		{ DXGI_FORMAT_R8G8B8A8_UINT,         DXGI_FORMAT_R8G8B8A8_UINT,         DXGI_FORMAT_R8G8B8A8_UINT,      DXGI_FORMAT_R8G8B8A8_UINT },         // R8G8B8A8_Uint
		{ DXGI_FORMAT_R8G8B8A8_SNORM,        DXGI_FORMAT_R8G8B8A8_SNORM,        DXGI_FORMAT_R8G8B8A8_SNORM,     DXGI_FORMAT_R8G8B8A8_SNORM },        // R8G8B8A8_Snorm
		{ DXGI_FORMAT_B8G8R8A8_UNORM,        DXGI_FORMAT_B8G8R8A8_UNORM,        DXGI_FORMAT_B8G8R8A8_UNORM,     DXGI_FORMAT_B8G8R8A8_UNORM_SRGB },   // B8G8R8A8_Unorm
		{ DXGI_FORMAT_R9G9B9E5_SHAREDEXP,    DXGI_FORMAT_R9G9B9E5_SHAREDEXP,    DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_R9G9B9E5_SHAREDEXP },    // R9G9B9E5_Ufloat
		{ DXGI_FORMAT_R10G10B10A2_UNORM,     DXGI_FORMAT_R10G10B10A2_UNORM,     DXGI_FORMAT_R10G10B10A2_UNORM,  DXGI_FORMAT_R10G10B10A2_UNORM },     // R10G10B10A2_Unorm
		{ DXGI_FORMAT_R11G11B10_FLOAT,       DXGI_FORMAT_R11G11B10_FLOAT,       DXGI_FORMAT_R11G11B10_FLOAT,    DXGI_FORMAT_R11G11B10_FLOAT },       // R11G11B10_Float
		{ DXGI_FORMAT_R16G16B16A16_FLOAT,    DXGI_FORMAT_R16G16B16A16_FLOAT,    DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT },    // R16G16B16A16_Float
		{ DXGI_FORMAT_R32G32_UINT,           DXGI_FORMAT_R32G32_UINT,           DXGI_FORMAT_R32G32_UINT,        DXGI_FORMAT_R32G32_UINT },           // R32G32_Uint
		{ DXGI_FORMAT_R32G32_FLOAT,          DXGI_FORMAT_R32G32_FLOAT,          DXGI_FORMAT_R32G32_FLOAT,       DXGI_FORMAT_R32G32_FLOAT },          // R32G32_Float
		{ DXGI_FORMAT_R32G32B32A32_FLOAT,    DXGI_FORMAT_R32G32B32A32_FLOAT,    DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT },    // R32G32B32A32_Float
		{ DXGI_FORMAT_R16_TYPELESS,          DXGI_FORMAT_R16_UNORM,             DXGI_FORMAT_D16_UNORM,          DXGI_FORMAT_R16_UNORM },             // D16_Unorm
		{ DXGI_FORMAT_R32_TYPELESS,          DXGI_FORMAT_R32_FLOAT,             DXGI_FORMAT_D32_FLOAT,          DXGI_FORMAT_R32_FLOAT },             // D32_Float
		{ DXGI_FORMAT_R32G8X24_TYPELESS,     DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS }, // D32_Float_S8_Uint
		{ DXGI_FORMAT_BC1_UNORM,             DXGI_FORMAT_BC1_UNORM,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC1_UNORM_SRGB },        // Bc1Rgba_Unorm
		{ DXGI_FORMAT_BC2_UNORM,             DXGI_FORMAT_BC2_UNORM,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC2_UNORM_SRGB },        // Bc2Rgba_Unorm
		{ DXGI_FORMAT_BC3_UNORM,             DXGI_FORMAT_BC3_UNORM,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC3_UNORM_SRGB },        // Bc3Rgba_Unorm
		{ DXGI_FORMAT_BC4_UNORM,             DXGI_FORMAT_BC4_UNORM,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC4_UNORM },             // Bc4R_Unorm
		{ DXGI_FORMAT_BC5_UNORM,             DXGI_FORMAT_BC5_UNORM,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC5_UNORM },             // Bc5Rg_Unorm
		{ DXGI_FORMAT_BC6H_SF16,             DXGI_FORMAT_BC6H_SF16,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC6H_SF16 },             // Bc6HRgb_Float
		{ DXGI_FORMAT_BC7_UNORM,             DXGI_FORMAT_BC7_UNORM,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC7_UNORM_SRGB },        // Bc7Rgba_Unorm
		{ DXGI_FORMAT_BC6H_UF16,             DXGI_FORMAT_BC6H_UF16,             DXGI_FORMAT_UNKNOWN,            DXGI_FORMAT_BC6H_UF16 },             // Bc6HRgb_Ufloat
		{ DXGI_FORMAT_R32G32B32A32_UINT,     DXGI_FORMAT_R32G32B32A32_UINT,     DXGI_FORMAT_R32G32B32A32_UINT,  DXGI_FORMAT_R32G32B32A32_UINT },     // R32G32B32A32_Uint
		{ DXGI_FORMAT_R16_UNORM,             DXGI_FORMAT_R16_UNORM,             DXGI_FORMAT_R16_UNORM,          DXGI_FORMAT_R16_UNORM },             // R16_Unorm
	};
	static_assert(std::size(FormatTable) == static_cast<size_t>(TextureFormat::Count), "TextureFormat table size mismatch");

	[[nodiscard]] inline constexpr const FormatMapping& GetFormatMapping(TextureFormat format)
	{
		return FormatTable[static_cast<size_t>(format)];
	}

	[[nodiscard]] inline constexpr DXGI_FORMAT ToResourceFormat(TextureFormat format)
	{
		return GetFormatMapping(format).resource;
	}

	[[nodiscard]] inline constexpr DXGI_FORMAT ToSrvFormat(TextureFormat format, bool srgb)
	{
		return srgb ? GetFormatMapping(format).srgb : GetFormatMapping(format).srv;
	}

	[[nodiscard]] inline constexpr DXGI_FORMAT ToRtvFormat(TextureFormat format, bool srgb)
	{
		const FormatMapping& mapping{ GetFormatMapping(format) };
		return srgb ? mapping.srgb : mapping.rtvOrDsv;
	}

	[[nodiscard]] inline constexpr DXGI_FORMAT ToDsvFormat(TextureFormat format)
	{
		return GetFormatMapping(format).rtvOrDsv;
	}

	/** スワップチェーンはsRGBフォーマット不可(RTVだけsRGBにする)。 */
	[[nodiscard]] inline constexpr DXGI_FORMAT ToSwapChainFormat(TextureFormat format)
	{
		return GetFormatMapping(format).resource;
	}

	/** ステンシルプレーンを uint として読む SRV フォーマット(PlaneSlice=1 と組で使う)。ステンシル無しは UNKNOWN。 */
	[[nodiscard]] inline constexpr DXGI_FORMAT ToStencilSrvFormat(TextureFormat format)
	{
		return format == TextureFormat::D32_Float_S8_Uint ? DXGI_FORMAT_X32_TYPELESS_G8X24_UINT : DXGI_FORMAT_UNKNOWN;
	}

	/** 読み取り専用 DSV のフラグ。ステンシルを持つフォーマットは両プレーンとも読み取り専用にする(DEPTH_STENCIL_READ レイアウトと整合)。 */
	[[nodiscard]] inline constexpr D3D12_DSV_FLAGS ToReadOnlyDsvFlags(TextureFormat format)
	{
		return IsStencilFormat(format)
			? (D3D12_DSV_FLAG_READ_ONLY_DEPTH | D3D12_DSV_FLAG_READ_ONLY_STENCIL)
			: D3D12_DSV_FLAG_READ_ONLY_DEPTH;
	}

	//----------------------------------------------------------------------
	// バリア
	//----------------------------------------------------------------------

	struct SyncAccess final
	{
		D3D12_BARRIER_SYNC sync{ D3D12_BARRIER_SYNC_NONE };
		D3D12_BARRIER_ACCESS access{ D3D12_BARRIER_ACCESS_NO_ACCESS };
	};

	/** PipelineAccessフラグの全ビットを畳み込んでD3D12のSYNC/ACCESSにする。 */
	[[nodiscard]] inline SyncAccess ToSyncAccess(PipelineAccess access)
	{
		if (access == PipelineAccess::Undefined)
		{
			return { D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS };
		}

		D3D12_BARRIER_SYNC sync{ D3D12_BARRIER_SYNC_NONE };
		D3D12_BARRIER_ACCESS d3d12Access{};

		const auto has = [access](PipelineAccess flag) { return EnumContainsFlags(access, flag); };

		if (has(PipelineAccess::Present))
		{
			sync |= D3D12_BARRIER_SYNC_ALL;
			d3d12Access |= D3D12_BARRIER_ACCESS_COMMON;
		}
		if (has(PipelineAccess::SrvCompute))
		{
			sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
		}
		if (has(PipelineAccess::SrvPixel))
		{
			sync |= D3D12_BARRIER_SYNC_PIXEL_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
		}
		if (has(PipelineAccess::SrvNonPixel))
		{
			sync |= D3D12_BARRIER_SYNC_NON_PIXEL_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
		}
		if (has(PipelineAccess::CopySrc))
		{
			sync |= D3D12_BARRIER_SYNC_COPY;
			d3d12Access |= D3D12_BARRIER_ACCESS_COPY_SOURCE;
		}
		if (has(PipelineAccess::DsvRead))
		{
			sync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL;
			d3d12Access |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
		}
		if (has(PipelineAccess::IndexRead))
		{
			sync |= D3D12_BARRIER_SYNC_INDEX_INPUT;
			d3d12Access |= D3D12_BARRIER_ACCESS_INDEX_BUFFER;
		}
		if (has(PipelineAccess::IndirectArgs))
		{
			sync |= D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;
			d3d12Access |= D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;
		}
		if (has(PipelineAccess::CbvGraphics))
		{
			sync |= D3D12_BARRIER_SYNC_ALL_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_CONSTANT_BUFFER;
		}
		if (has(PipelineAccess::Rtv))
		{
			sync |= D3D12_BARRIER_SYNC_RENDER_TARGET;
			d3d12Access |= D3D12_BARRIER_ACCESS_RENDER_TARGET;
		}
		if (has(PipelineAccess::CopyDst))
		{
			sync |= D3D12_BARRIER_SYNC_COPY;
			d3d12Access |= D3D12_BARRIER_ACCESS_COPY_DEST;
		}
		if (has(PipelineAccess::DsvWrite))
		{
			sync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL;
			d3d12Access |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
		}
		if (has(PipelineAccess::UavCompute))
		{
			sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
		}
		if (has(PipelineAccess::UavGraphics))
		{
			sync |= D3D12_BARRIER_SYNC_ALL_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
		}
		if (has(PipelineAccess::AccelStructBuild))
		{
			// ビルドは結果へ書き、TLAS ビルドは入力 BLAS を読む(両アクセスを立てる)。加速構造のコピー(コンパクション)も同じ段に含める。
			sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE;
			d3d12Access |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE
				| D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;
		}
		if (has(PipelineAccess::AccelStructRead))
		{
			// シェーダの RayQuery 参照(コンピュート/ピクセル両方をカバー)。
			sync |= D3D12_BARRIER_SYNC_ALL_SHADING;
			d3d12Access |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;
		}

		return { sync, d3d12Access };
	}

	/**
	* テクスチャバリア用のレイアウト。フラグから優先度順に1つ選択する。
	* 書き込み系レイアウトと他のアクセスは併用できないため、組み合わせはアサートで弾く。
	*/
	[[nodiscard]] inline D3D12_BARRIER_LAYOUT ToTextureLayout(PipelineAccess access)
	{
		const auto has = [access](PipelineAccess flag) { return EnumContainsFlags(access, flag); };

		if (access == PipelineAccess::Undefined)
		{
			return D3D12_BARRIER_LAYOUT_UNDEFINED;
		}
		if (has(PipelineAccess::Rtv))
		{
			ZEN_ASSERT(access == PipelineAccess::Rtv);
			return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
		}
		if (has(PipelineAccess::DsvWrite))
		{
			ZEN_ASSERT(access == PipelineAccess::DsvWrite);
			return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
		}
		if (has(PipelineAccess::DsvRead))
		{
			// 読み取り専用 depth を SRV と同時に読む(readOnly DSV + シェーダ読み)。
			// DEPTH_STENCIL_READ は depth 専用・GENERIC_READ は SRV/コピー専用で、両方を許すのは
			// DIRECT_QUEUE_GENERIC_READ(direct キュー限定の全読み取りレイアウト)のみ。
			// compute キューの読み手は RenderGraph が和集合の compute 互換部分(SrvCompute)へ遷移させるので、
			// このレイアウトは direct キューでしか使われない(RenderGraph::Compile の readTargetForQueue)。
			if (has(PipelineAccess::SrvCompute) || has(PipelineAccess::SrvPixel) || has(PipelineAccess::SrvNonPixel))
			{
				return D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ;
			}
			return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
		}
		if (has(PipelineAccess::UavCompute) || has(PipelineAccess::UavGraphics))
		{
			return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
		}
		if (has(PipelineAccess::CopyDst))
		{
			ZEN_ASSERT(access == PipelineAccess::CopyDst);
			return D3D12_BARRIER_LAYOUT_COPY_DEST;
		}
		if (has(PipelineAccess::SrvCompute) || has(PipelineAccess::SrvPixel) || has(PipelineAccess::SrvNonPixel))
		{
			// シェーダ読みとコピー元読みの併用(同じ版を SRV で読むパスと、リードバック等で
			// コピー元にするパスが同じ遷移へまとまる場合)。SHADER_RESOURCE を選ぶと
			// AccessAfter の COPY_SOURCE ビットと矛盾してデバイスが外れるため、両方を許す
			// 読み取りレイアウトへ逃がす。depth 読み + SRV と同じ扱い。
			// DIRECT_QUEUE_ 版ではなくキュー非依存の GENERIC_READ を使うのは、SRV 読みが
			// async compute のバッチから来ることがあるため。
			if (has(PipelineAccess::CopySrc))
			{
				return D3D12_BARRIER_LAYOUT_GENERIC_READ;
			}
			return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
		}
		if (has(PipelineAccess::CopySrc))
		{
			return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
		}
		if (has(PipelineAccess::Present))
		{
			return D3D12_BARRIER_LAYOUT_PRESENT;
		}

		ZEN_ASSERT_NOENTRY();
		return D3D12_BARRIER_LAYOUT_COMMON;
	}

	/** テクスチャバリアではSYNC_NONE/NO_ACCESS + UNDEFINEDの組(破棄)を許可する。Presentへの遷移はSYNC_ALL。 */
	[[nodiscard]] inline SyncAccess ToTextureSyncAccess(PipelineAccess access)
	{
		if (access == PipelineAccess::Undefined)
		{
			return { D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS };
		}
		if (access == PipelineAccess::Present)
		{
			return { D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COMMON };
		}
		return ToSyncAccess(access);
	}

	//----------------------------------------------------------------------
	// パイプライン
	//----------------------------------------------------------------------

	[[nodiscard]] inline constexpr D3D12_COMPARISON_FUNC ToComparisonFunc(CompareOp op)
	{
		switch (op)
		{
		case CompareOp::Never:        return D3D12_COMPARISON_FUNC_NEVER;
		case CompareOp::Less:         return D3D12_COMPARISON_FUNC_LESS;
		case CompareOp::Equal:        return D3D12_COMPARISON_FUNC_EQUAL;
		case CompareOp::LessEqual:    return D3D12_COMPARISON_FUNC_LESS_EQUAL;
		case CompareOp::Greater:      return D3D12_COMPARISON_FUNC_GREATER;
		case CompareOp::NotEqual:     return D3D12_COMPARISON_FUNC_NOT_EQUAL;
		case CompareOp::GreaterEqual: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
		case CompareOp::Always:
		default:                      return D3D12_COMPARISON_FUNC_ALWAYS;
		}
	}

	[[nodiscard]] inline constexpr D3D12_STENCIL_OP ToStencilOp(StencilOp op)
	{
		switch (op)
		{
		case StencilOp::Zero:           return D3D12_STENCIL_OP_ZERO;
		case StencilOp::Replace:        return D3D12_STENCIL_OP_REPLACE;
		case StencilOp::IncrementClamp: return D3D12_STENCIL_OP_INCR_SAT;
		case StencilOp::DecrementClamp: return D3D12_STENCIL_OP_DECR_SAT;
		case StencilOp::Invert:         return D3D12_STENCIL_OP_INVERT;
		case StencilOp::IncrementWrap:  return D3D12_STENCIL_OP_INCR;
		case StencilOp::DecrementWrap:  return D3D12_STENCIL_OP_DECR;
		case StencilOp::Keep:
		default:                        return D3D12_STENCIL_OP_KEEP;
		}
	}

	[[nodiscard]] inline constexpr D3D12_DEPTH_STENCILOP_DESC ToStencilFace(const StencilFaceDesc& face)
	{
		return D3D12_DEPTH_STENCILOP_DESC
		{
			.StencilFailOp = ToStencilOp(face.failOp),
			.StencilDepthFailOp = ToStencilOp(face.depthFailOp),
			.StencilPassOp = ToStencilOp(face.passOp),
			.StencilFunc = ToComparisonFunc(face.compareOp)
		};
	}

	/** RHI の DepthStencilDesc → D3D12(グラフィックス PSO / メッシュ PSO ストリーム共用)。 */
	[[nodiscard]] inline constexpr D3D12_DEPTH_STENCIL_DESC ToDepthStencilDesc(const DepthStencilDesc& desc)
	{
		return D3D12_DEPTH_STENCIL_DESC
		{
			.DepthEnable = desc.depthTestEnable,
			.DepthWriteMask = desc.depthWriteEnable ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO,
			.DepthFunc = ToComparisonFunc(desc.depthCompareOp),
			.StencilEnable = desc.stencilTestEnable,
			.StencilReadMask = desc.stencilReadMask,
			.StencilWriteMask = desc.stencilWriteMask,
			.FrontFace = ToStencilFace(desc.frontFace),
			.BackFace = ToStencilFace(desc.backFace)
		};
	}

	//----------------------------------------------------------------------
	// 動的サンプラ
	//----------------------------------------------------------------------

	[[nodiscard]] inline constexpr D3D12_TEXTURE_ADDRESS_MODE ToAddressMode(SamplerAddressMode mode)
	{
		switch (mode)
		{
		case SamplerAddressMode::Mirror:     return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
		case SamplerAddressMode::Clamp:      return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		case SamplerAddressMode::Border:     return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
		case SamplerAddressMode::MirrorOnce: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
		case SamplerAddressMode::Wrap:
		default:                             return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		}
	}

	/**
	* min/mag/mip の Point/Linear の組み合わせ(+ 比較・異方性)を D3D12_FILTER に畳む。
	* D3D12_FILTER は「基本フィルタ + 縮小種別」のビット合成なので、D3D12_ENCODE_BASIC_FILTER と同じ規則で組む。
	*/
	[[nodiscard]] inline constexpr D3D12_FILTER ToFilter(const SamplerDesc& desc)
	{
		const D3D12_FILTER_REDUCTION_TYPE reduction{ desc.compareEnable
			? D3D12_FILTER_REDUCTION_TYPE_COMPARISON : D3D12_FILTER_REDUCTION_TYPE_STANDARD };
		if (desc.maxAnisotropy > 1)
		{
			return D3D12_ENCODE_ANISOTROPIC_FILTER(reduction);
		}
		const auto toType = [](SamplerFilter filter)
		{
			return filter == SamplerFilter::Point ? D3D12_FILTER_TYPE_POINT : D3D12_FILTER_TYPE_LINEAR;
		};
		return D3D12_ENCODE_BASIC_FILTER(toType(desc.minFilter), toType(desc.magFilter), toType(desc.mipFilter), reduction);
	}

	[[nodiscard]] inline D3D12_SAMPLER_DESC ToSamplerDesc(const SamplerDesc& desc)
	{
		D3D12_SAMPLER_DESC d3d12Desc
		{
			.Filter = ToFilter(desc),
			.AddressU = ToAddressMode(desc.addressU),
			.AddressV = ToAddressMode(desc.addressV),
			.AddressW = ToAddressMode(desc.addressW),
			.MipLODBias = desc.mipLodBias,
			.MaxAnisotropy = desc.maxAnisotropy > 1 ? static_cast<UINT>(desc.maxAnisotropy) : 1u,
			.ComparisonFunc = desc.compareEnable ? ToComparisonFunc(desc.compareOp) : D3D12_COMPARISON_FUNC_NEVER,
			.BorderColor = { 0.0f, 0.0f, 0.0f, 0.0f },
			.MinLOD = desc.minLod,
			.MaxLOD = desc.maxLod
		};
		switch (desc.borderColor)
		{
		case SamplerBorderColor::OpaqueBlack:
			d3d12Desc.BorderColor[3] = 1.0f;
			break;
		case SamplerBorderColor::OpaqueWhite:
			d3d12Desc.BorderColor[0] = d3d12Desc.BorderColor[1] = d3d12Desc.BorderColor[2] = d3d12Desc.BorderColor[3] = 1.0f;
			break;
		case SamplerBorderColor::TransparentBlack:
		default:
			break;
		}
		return d3d12Desc;
	}

	[[nodiscard]] inline constexpr D3D12_CULL_MODE ToCullMode(CullMode mode)
	{
		switch (mode)
		{
		case CullMode::Front: return D3D12_CULL_MODE_FRONT;
		case CullMode::Back:  return D3D12_CULL_MODE_BACK;
		case CullMode::None:
		default:              return D3D12_CULL_MODE_NONE;
		}
	}

	[[nodiscard]] inline constexpr D3D12_BLEND ToBlend(BlendFactor factor)
	{
		switch (factor)
		{
		case BlendFactor::Zero:        return D3D12_BLEND_ZERO;
		case BlendFactor::One:         return D3D12_BLEND_ONE;
		case BlendFactor::SrcColor:    return D3D12_BLEND_SRC_COLOR;
		case BlendFactor::InvSrcColor: return D3D12_BLEND_INV_SRC_COLOR;
		case BlendFactor::SrcAlpha:    return D3D12_BLEND_SRC_ALPHA;
		case BlendFactor::InvSrcAlpha: return D3D12_BLEND_INV_SRC_ALPHA;
		case BlendFactor::DstColor:    return D3D12_BLEND_DEST_COLOR;
		case BlendFactor::InvDstColor: return D3D12_BLEND_INV_DEST_COLOR;
		case BlendFactor::DstAlpha:    return D3D12_BLEND_DEST_ALPHA;
		case BlendFactor::InvDstAlpha: return D3D12_BLEND_INV_DEST_ALPHA;
		default:                       return D3D12_BLEND_ONE;
		}
	}

	[[nodiscard]] inline constexpr D3D12_BLEND_OP ToBlendOp(BlendOp op)
	{
		switch (op)
		{
		case BlendOp::Subtract:        return D3D12_BLEND_OP_SUBTRACT;
		case BlendOp::ReverseSubtract: return D3D12_BLEND_OP_REV_SUBTRACT;
		case BlendOp::Min:             return D3D12_BLEND_OP_MIN;
		case BlendOp::Max:             return D3D12_BLEND_OP_MAX;
		case BlendOp::Add:
		default:                       return D3D12_BLEND_OP_ADD;
		}
	}

	[[nodiscard]] inline constexpr D3D12_PRIMITIVE_TOPOLOGY_TYPE ToTopologyType(PrimitiveTopology topology)
	{
		switch (topology)
		{
		case PrimitiveTopology::LineList:  return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
		case PrimitiveTopology::PointList: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
		case PrimitiveTopology::TriangleList:
		case PrimitiveTopology::TriangleStrip:
		default:                           return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		}
	}

	[[nodiscard]] inline constexpr D3D_PRIMITIVE_TOPOLOGY ToTopology(PrimitiveTopology topology)
	{
		switch (topology)
		{
		case PrimitiveTopology::TriangleStrip: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
		case PrimitiveTopology::LineList:      return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
		case PrimitiveTopology::PointList:     return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
		case PrimitiveTopology::TriangleList:
		default:                               return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		}
	}

	/** BLAS のビルドフラグ(生成時の prebuild とビルド/更新の記録で同じ値を使うこと)。 */
	[[nodiscard]] inline D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS BlasBuildFlags(bool allowUpdate, bool allowCompaction = false)
	{
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags{ D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE };
		flags |= allowUpdate ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
		flags |= allowCompaction ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
		return flags;
	}

	[[nodiscard]] inline D3D12_RAYTRACING_INSTANCE_FLAGS ToInstanceFlags(TlasInstanceFlags flags)
	{
		const auto has = [flags](TlasInstanceFlags flag) { return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(flag)) != 0; };
		uint32_t result{ D3D12_RAYTRACING_INSTANCE_FLAG_NONE };
		result |= has(TlasInstanceFlags::TriangleCullDisable) ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE : 0u;
		result |= has(TlasInstanceFlags::TriangleFrontCounterClockwise) ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE : 0u;
		result |= has(TlasInstanceFlags::ForceOpaque) ? D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE : 0u;
		result |= has(TlasInstanceFlags::ForceNonOpaque) ? D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE : 0u;
		return static_cast<D3D12_RAYTRACING_INSTANCE_FLAGS>(result);
	}
}
