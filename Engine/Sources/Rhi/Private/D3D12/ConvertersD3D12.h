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
			// ビルドは結果へ書き、TLAS ビルドは入力 BLAS を読む(両アクセスを立てる)。
			sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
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
			// depth に触るパスは全て direct キュー(非 async)なので成立する。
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
}
