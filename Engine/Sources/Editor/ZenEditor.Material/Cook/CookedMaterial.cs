using System.Collections.Generic;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// cook 済みマテリアルのメタデータ(v2)。<b>tagged binary(ZTBS)</b>で Payload に保存し、
    /// ランタイム C++(<c>ResMaterial::Serialize</c>)が名前で読む。フィールド名がランタイムとの契約。
    /// 実体データは znasset の bulk セクションに置く:
    ///   bulk[ParamBlockChunk]    = パラメータブロック(生成シェーダの GeneratedMaterialParams と同レイアウト。
    ///                              既定値焼き込み済み。テクスチャ欄は invalid=0xFFFFFFFF)
    ///   bulk[PixelShaderChunk]   = 生成 PS の DXIL(G-Buffer 直描き)
    ///   bulk[ResolveShaderChunk] = 生成 PS の DXIL(VisBuffer マテリアルリゾルブ。v3 で追加)
    /// </summary>
    public sealed class CookedMaterial
    {
        /// <summary>生成ソースのハッシュ(PSO 共有キー。同一グラフ構造 = 同一ハッシュ = PSO 共有)。</summary>
        public string SourceHash { get; set; } = string.Empty;

        /// <summary>パラメータブロックの bulk チャンク index。</summary>
        public uint ParamBlockChunk { get; set; }

        /// <summary>生成 PS DXIL の bulk チャンク index。</summary>
        public uint PixelShaderChunk { get; set; }

        /// <summary>VisBuffer リゾルブ用 PS DXIL の bulk チャンク index(VisBufferResolvePixelStage&lt;M&gt;)。</summary>
        public uint ResolveShaderChunk { get; set; }

        /// <summary>テクスチャ参照(ランタイムが Guid → bindless SRV に解決してブロックへ書く)。</summary>
        public List<CookedMaterialTexture> Textures { get; set; } = new();
    }

    /// <summary>パラメータブロック内のテクスチャ参照 1 つ。</summary>
    public sealed class CookedMaterialTexture
    {
        /// <summary>ブロック内のバイトオフセット(uint フィールドの位置)。</summary>
        public uint Offset { get; set; }

        public ulong GuidLow { get; set; }
        public ulong GuidHigh { get; set; }
    }
}
