using System;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// マテリアルグラフ 1 枚を「ランタイムが読む形」へ焼く共通処理。<see cref="MaterialCooker"/> と
    /// <see cref="MaterialInstanceCooker"/> の両方から使う — インスタンスは**親と同じ焼き上がり**を作り、
    /// パラメータブロックの一部だけ override 値で差し替える(自己完結 product。ランタイムは親子を区別しない)。
    /// </summary>
    internal sealed class MaterialBakeResult
    {
        public required SlangCompileResult Compiled { get; init; }

        /// <summary>GeneratedMaterialParams と同レイアウトのブロック(既定値焼き込み済み)。</summary>
        public required byte[] ParamBlock { get; init; }

        /// <summary>パラメータ表({ guid, name, offset, components })。</summary>
        public required List<ZenEditor.Generated.Cpp.MaterialProductParameterData> Parameters { get; init; }

        /// <summary>テクスチャ参照表。</summary>
        public required List<ZenEditor.Generated.Cpp.MaterialProductTextureData> Textures { get; init; }

        /// <summary>Material Parameter Collection の参照表(MaterialParameterCollection.md)。</summary>
        public required List<ZenEditor.Generated.Cpp.MaterialProductCollectionRefData> Collections { get; init; }

        /// <summary>
        /// サブサーフェスのプロファイルの枠番号の欄(パラメータブロック内の位置。無し = 0xFFFFFFFF)。
        /// Shading Model = SubsurfaceProfile のときだけある(SubsurfaceScattering.md §8.1)。
        /// </summary>
        public uint SubsurfaceProfileOffset { get; init; } = 0xFFFFFFFFu;

        /// <summary>
        /// G-Buffer 直描き PS。**Opaque/Masked のときだけ**非 null(半透明はモード別ロード契約で
        /// G-Buffer 系 chunk 自体が不在 = ランタイム ResMaterial は forward だけを必須検証する)。
        /// </summary>
        public required byte[]? PixelShader { get; init; }

        /// <summary>VisBuffer リゾルブ PS。Opaque/Masked のときだけ非 null(半透明は VisBuffer 非対象)。</summary>
        public required byte[]? ResolveShader { get; init; }

        /// <summary>
        /// 半透明 forward 用 PS(MeshMaterialForwardLitPixelStage = premultiplied HDR color+alpha)。
        /// **Translucent/Additive のときだけ**非 null。Additive との差は生成 PS の alpha 出力のみ
        /// (ソースに焼かれる = SourceHash が分かれ PSO は共有されないが、ステートは同一)。
        /// </summary>
        public required byte[]? ForwardShader { get; init; }

        /// <summary>
        /// エフェクトの粒用 PS(EffectParticleMaterialPixelStage = 粒の b0 で動く forward 段。EffectSystem.md §3-2)。
        /// **Translucent/Additive のときだけ**非 null。コンパイルに失敗しても cook は通す(メッシュ用のマテリアルとしては
        /// 使える)= null + <see cref="Warnings"/>(粒は組み込みスプライトで描かれる)。
        /// </summary>
        public byte[]? ParticleShader { get; init; }

        /// <summary>レイトレのヒット面を焼く CS(RtSurfaceBake.md)。コンパイルに失敗したら null + 警告(RT は解析の値に戻る)。</summary>
        public byte[]? SurfaceBakeShader { get; init; }

        /// <summary>cook を止めない問題(粒用 PS のコンパイル失敗など)。</summary>
        public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();

        /// <summary>
        /// シャドウ depth 用 PS(マスク評価+discard のみ)。**Masked のときだけ**非 null。
        /// Opaque は null = product にチャンク自体が載らない(bulk 3 本のまま不変)。
        /// </summary>
        public required byte[]? ShadowShader { get; init; }

        /// <summary>
        /// ポイントライト距離マップ用 PS(マスク discard + 正規化距離出力)。**Masked または WPO**のとき
        /// 非 null(WPO は VS が動く=共通 PSO の共有 VS ではオフセットが乗らないため per-material PSO が要る。
        /// Opaque+WPO でもテンプレートのマスク分岐はコンパイル時に消える)。
        /// </summary>
        public required byte[]? ShadowDistanceShader { get; init; }

        /// <summary>
        /// 生成 VS(MeshMaterialVertexStage&lt;GeneratedMaterial&gt; = WPO 適用の頂点 pull)。
        /// **usesVertexStage(Position Offset 接続)のときだけ**非 null。G-Buffer/シャドウ depth/距離マップの
        /// per-material PSO が共有する(b1 差し替え規約は共有 VS と同じ = viewProj 以外読まない)。
        /// </summary>
        public required byte[]? VertexShader { get; init; }

        /// <summary>
        /// VisBuffer マスクラスタ用 PS(VisBufferMaskPixelStage = マスク評価+discard+payload 出力)。
        /// Masked のみ非 null。エンジン MS(MsVisBufferRasterMasked)と対のメッシュ PSO になる。
        /// </summary>
        public required byte[]? VisBufferMaskShader { get; init; }

        /// <summary>生成ソースのハッシュ = PSO 共有キー。インスタンスも親と同じ値になる。</summary>
        public required string SourceHash { get; init; }
    }

    internal static class MaterialBake
    {
        // MeshMaterial.slang(テンプレート)へ差し込む PS エントリ。C++ MaterialShaderCache が PSO 化する。
        public const string PixelEntryPoint = "PsMaterial";

        // VisBuffer マテリアルリゾルブのエントリ(VisBufferResolve テンプレートへ同じ GeneratedMaterial を差し込む。
        // **コンピュート**: エンジンの分類 CS が詰めた quad リストをバケット毎 DispatchIndirect で回す)。
        public const string ResolveEntryPoint = "CsMaterialResolve";

        // シャドウ depth 用エントリ(Masked のみ。MeshMaterialShadowPixelStage = マスク評価+discard)。
        public const string ShadowEntryPoint = "PsMaterialShadow";

        // ポイントライト距離マップ用エントリ(Masked のみ。マスク discard + R16F 正規化距離)。
        public const string ShadowDistanceEntryPoint = "PsMaterialShadowDistance";

        // VisBuffer マスクラスタ用エントリ(Masked のみ。VisBufferRasterMask テンプレートへ差し込む)。
        public const string VisBufferMaskEntryPoint = "PsMaterialVisBufferMask";

        // 生成 VS のエントリ(usesVertexStage = WPO のみ。MeshMaterialVertexStage<GeneratedMaterial>)。
        public const string VertexEntryPoint = "VsMaterial";

        // 半透明 forward のエントリ(Translucent/Additive のみ。MeshMaterialForwardLitPixelStage)。
        public const string ForwardEntryPoint = "PsMaterialForward";

        // エフェクトの粒用エントリ(Translucent/Additive のみ。EffectParticleMaterialPixelStage)。
        public const string ParticleEntryPoint = "PsMaterialParticle";

        // SingleLayerWater のエントリ(OceanWaterPixelStage。product 上は forward chunk に載る)。
        public const string WaterEntryPoint = "PsMaterialWater";

        // デカールのエントリ(DecalMaterialPixelStage。product 上は forward chunk に載る。Docs/Design/Decal.md)。
        public const string DecalEntryPoint = "PsMaterialDecal";

        // レイトレのヒット面を UV 空間に焼く CS(MaterialSurfaceBakeComputeStage。Docs/Design/RtSurfaceBake.md)。全ブレンドモードで焼く。
        public const string SurfaceBakeEntryPoint = "CsMaterialSurfaceBake";

        // 生成ソース+エントリ → DXIL のメモ。同じ親から作られたインスタンスを複数焼くとき、
        // 生成ソースは全て同一(パラメータ値はソースに焼かれない)なので slangc 起動が 1 回で済む。
        // L1(プロセス内)。キーに SharedCacheStamp(シェーダモジュール+コンパイラの内容)を含める = ZnShaders を編集して
        // stamp が変わったら旧 DXIL を返さない(Include 依存の変更をシェーダキャッシュ全層へ反映する。2026-09-27 監査)。
        private static readonly ConcurrentDictionary<(string Stamp, string Source, string Entry), byte[]> ShaderCache = new();

        /// <summary>
        /// グラフの**レイアウトだけ**を作る(コード生成 + パラメータ配置。シェーダはコンパイルしない)。マテリアルインスタンスの cook が、
        /// 根の表に無い・種別の違う上書きを落とすのに使う(Docs/Design/MaterialInstance.md §3)。表は <see cref="TryBake"/> と同じ関数から
        /// 作るので、根の product の表と一致する。
        /// </summary>
        internal static bool TryBuildLayout(
            MaterialGraph graph,
            out List<ZenEditor.Generated.Cpp.MaterialProductParameterData> parameters,
            out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures,
            out IReadOnlyList<string> errors)
        {
            SlangCompileResult compiled = new SlangMaterialCompiler().Compile(graph);
            if (compiled.HasErrors)
            {
                parameters = new();
                textures = new();
                errors = compiled.Diagnostics
                    .Where(d => d.Severity == DiagnosticSeverity.Error)
                    .Select(d => $"Material graph: {d.Message}")
                    .ToArray();
                return false;
            }
            _ = BuildParamBlock(compiled, out parameters, out textures, out _, out _);
            errors = Array.Empty<string>();
            return true;
        }

        /// <summary>
        /// マテリアルインスタンスの product を書く(根の Guid + 上書きだけ。シェーダ・表・ブロックは持たない。MaterialInstance.md §1)。
        /// ImportMap = 根(Hard。Include かつ Reference)+ 上書き先のテクスチャ(Hard。根が今も使っているかに関係なく必須)。
        /// </summary>
        public static void WriteInstance(
            string outputPath,
            AssetId assetId,
            AssetTypeId assetTypeId,
            AssetId root,
            IEnumerable<ZenEditor.Generated.Cpp.MaterialProductValueOverrideData> values,
            IEnumerable<ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData> textures,
            AssetId subsurfaceProfile = default)
        {
            // subsurfaceProfile: 有効 = プロファイルの上書き(ランタイムが根へ結び付けるときに、根の指定の代わりに使う)。
            // 枠番号の欄の位置は根のもの(インスタンスの product には載せない = SubsurfaceProfileOffsetPlusOne は 0 のまま)。
            var product = new ZenEditor.Generated.Cpp.MaterialProductWriter { InstanceRoot = root, SubsurfaceProfile = subsurfaceProfile };
            product.ValueOverrides.AddRange(values);
            product.TextureOverrides.AddRange(textures);
            byte[] payload = product.Build();

            var header = new AssetFileHeader
            {
                AssetId = assetId,
                AssetTypeId = assetTypeId,
                SchemaVersion = ZenEditor.Generated.Cpp.MaterialProductWriter.ProductVersion,
                IsProduct = true,
            };
            header.Imports.AddRange(product.TextureOverrides.Select(t => t.Texture)
                .Append(subsurfaceProfile)
                .Prepend(root)
                .Where(id => id.IsValid)
                .Distinct()
                .Select(id => new AssetImport(id, AssetRefKind.Hard)));

            string? directory = Path.GetDirectoryName(outputPath);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }
            File.WriteAllBytes(outputPath, AssetFile.ToBytes(header, payload));
        }

        /// <summary>グラフを焼く。失敗時は <paramref name="errors"/> にエラーを詰めて false。</summary>
        public static bool TryBake(
            MaterialGraph graph, out MaterialBakeResult? result, out IReadOnlyList<string> errors)
        {
            result = null;

            SlangCompileResult compiled = new SlangMaterialCompiler().Compile(graph);
            if (compiled.HasErrors)
            {
                errors = compiled.Diagnostics
                    .Where(d => d.Severity == DiagnosticSeverity.Error)
                    .Select(d => $"Material graph: {d.Message}")
                    .ToArray();
                return false;
            }

            byte[] paramBlock = BuildParamBlock(
                compiled,
                out List<ZenEditor.Generated.Cpp.MaterialProductParameterData> parameters,
                out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures,
                out List<ZenEditor.Generated.Cpp.MaterialProductCollectionRefData> collections,
                out uint subsurfaceProfileOffset);

            // ---- Decal: デカールの PS だけを焼く(product 上は forward chunk = ランタイムのロード契約は半透明と同じ forward-only。
            //      メッシュの経路・影・RT の焼きは持たない。Docs/Design/Decal.md §3.3)。
            if (compiled.BlendMode == MaterialBlendMode.Decal)
            {
                byte[]? decalDxil = CompileCached(ComposeDecalShaderSource(compiled), DecalEntryPoint, out string decalLog);
                if (decalDxil == null)
                {
                    errors = new[] { $"Material decal PS のコンパイルに失敗: {decalLog}" };
                    return false;
                }
                result = new MaterialBakeResult
                {
                    Compiled = compiled,
                    ParamBlock = paramBlock,
                    Parameters = parameters,
                    Textures = textures,
                    Collections = collections,
                    SubsurfaceProfileOffset = subsurfaceProfileOffset,
                    PixelShader = null,
                    ResolveShader = null,
                    ForwardShader = decalDxil,
                    SurfaceBakeShader = null,
                    Warnings = new List<string>(),
                    ShadowShader = null,
                    ShadowDistanceShader = null,
                    VisBufferMaskShader = null,
                    VertexShader = null,
                    SourceHash = AssetHash.OfStringHex(compiled.Source),
                };
                errors = Array.Empty<string>();
                return true;
            }

            // ---- SingleLayerWater: 水テンプレート PS だけを焼く(product 上は forward chunk =
            //      ランタイムのロード契約は半透明と同じ forward-only。WPO 非対応 = 頂点変位はエンジン FFT)。
            if (compiled.BlendMode == MaterialBlendMode.SingleLayerWater)
            {
                byte[]? waterDxil = CompileCached(
                    ComposeWaterShaderSource(compiled), WaterEntryPoint, out string waterLog);
                if (waterDxil == null)
                {
                    errors = new[] { $"Material water PS のコンパイルに失敗: {waterLog}" };
                    return false;
                }
                var waterWarnings = new List<string>(RtSourceWarnings(compiled));
                byte[]? waterSurfaceBake = CompileSurfaceBake(compiled, waterWarnings);
                result = new MaterialBakeResult
                {
                    Compiled = compiled,
                    ParamBlock = paramBlock,
                    Parameters = parameters,
                    Textures = textures,
                    Collections = collections,
                    SubsurfaceProfileOffset = subsurfaceProfileOffset,
                    PixelShader = null,
                    ResolveShader = null,
                    ForwardShader = waterDxil,
                    SurfaceBakeShader = waterSurfaceBake,
                    Warnings = waterWarnings,
                    ShadowShader = null,
                    ShadowDistanceShader = null,
                    VisBufferMaskShader = null,
                    VertexShader = null,
                    SourceHash = AssetHash.OfStringHex(compiled.Source),
                };
                errors = Array.Empty<string>();
                return true;
            }

            // ---- 半透明(Translucent/Additive): forward PS(+WPO なら生成 VS)だけを焼く。
            //      G-Buffer/リゾルブ/シャドウ系は不在が正(モード別ロード契約 = TranslucencyPass.md §3。
            //      半透明は影を落とさず VisBuffer にも乗らない)。
            bool translucent = compiled.BlendMode is MaterialBlendMode.Translucent or MaterialBlendMode.Additive;
            byte[]? forwardDxil = null;
            if (translucent)
            {
                bool additive = compiled.BlendMode == MaterialBlendMode.Additive;
                forwardDxil = CompileCached(
                    ComposeForwardShaderSource(compiled, additive), ForwardEntryPoint, out string forwardLog);
                if (forwardDxil == null)
                {
                    errors = new[] { $"Material forward PS のコンパイルに失敗: {forwardLog}" };
                    return false;
                }
                byte[]? forwardVertexDxil = null;
                if (compiled.UsesVertexStage)
                {
                    forwardVertexDxil = CompileCached(
                        ComposeVertexShaderSource(compiled), VertexEntryPoint, out string forwardVsLog);
                    if (forwardVertexDxil == null)
                    {
                        errors = new[] { $"Material VS のコンパイルに失敗: {forwardVsLog}" };
                        return false;
                    }
                }
                // エフェクトの粒用 PS(同じマテリアルを粒にも貼れる)。失敗は警告(メッシュ用としては使える)。
                byte[]? particleDxil = CompileCached(
                    ComposeParticleShaderSource(compiled, additive), ParticleEntryPoint, out string particleLog);
                var warnings = new List<string>(RtSourceWarnings(compiled));
                if (particleDxil == null)
                {
                    warnings.Add($"Material particle PS のコンパイルに失敗(エフェクトの粒は組み込みスプライトで描かれます): {particleLog}");
                }
                byte[]? translucentSurfaceBake = CompileSurfaceBake(compiled, warnings);
                result = new MaterialBakeResult
                {
                    Compiled = compiled,
                    ParamBlock = paramBlock,
                    Parameters = parameters,
                    Textures = textures,
                    Collections = collections,
                    SubsurfaceProfileOffset = subsurfaceProfileOffset,
                    PixelShader = null,
                    ResolveShader = null,
                    ForwardShader = forwardDxil,
                    ParticleShader = particleDxil,
                    SurfaceBakeShader = translucentSurfaceBake,
                    Warnings = warnings,
                    ShadowShader = null,
                    ShadowDistanceShader = null,
                    VisBufferMaskShader = null,
                    VertexShader = forwardVertexDxil,
                    SourceHash = AssetHash.OfStringHex(compiled.Source),
                };
                errors = Array.Empty<string>();
                return true;
            }

            byte[]? dxil = CompileCached(ComposePixelShaderSource(compiled), PixelEntryPoint, out string log);
            if (dxil == null)
            {
                errors = new[] { $"Material PS のコンパイルに失敗: {log}" };
                return false;
            }
            byte[]? resolveDxil = CompileCached(ComposeResolveShaderSource(compiled), ResolveEntryPoint, out string resolveLog);
            if (resolveDxil == null)
            {
                errors = new[] { $"Material resolve CS のコンパイルに失敗: {resolveLog}" };
                return false;
            }
            // シャドウ depth / VisBuffer マスクラスタ用 PS は Masked のときだけ焼く
            // (WPO 無しの Opaque の bulk 構成は 3 本のまま不変)。
            byte[]? shadowDxil = null;
            byte[]? shadowDistanceDxil = null;
            byte[]? visBufferMaskDxil = null;
            if (compiled.BlendMode == MaterialBlendMode.Masked)
            {
                shadowDxil = CompileCached(ComposeShadowShaderSource(compiled), ShadowEntryPoint, out string shadowLog);
                if (shadowDxil == null)
                {
                    errors = new[] { $"Material shadow PS のコンパイルに失敗: {shadowLog}" };
                    return false;
                }
                visBufferMaskDxil = CompileCached(
                    ComposeVisBufferMaskShaderSource(compiled), VisBufferMaskEntryPoint, out string maskLog);
                if (visBufferMaskDxil == null)
                {
                    errors = new[] { $"Material VisBuffer mask PS のコンパイルに失敗: {maskLog}" };
                    return false;
                }
            }
            // 距離マップ PS は Masked **または WPO** で焼く(WPO は per-material VS が要る = 共通 PSO では
            // オフセットが乗らない。Opaque+WPO でもマスク分岐はコンパイル時に消えて距離出力だけ残る)。
            if (compiled.BlendMode == MaterialBlendMode.Masked || compiled.UsesVertexStage)
            {
                shadowDistanceDxil = CompileCached(
                    ComposeShadowDistanceShaderSource(compiled), ShadowDistanceEntryPoint, out string distanceLog);
                if (shadowDistanceDxil == null)
                {
                    errors = new[] { $"Material shadow distance PS のコンパイルに失敗: {distanceLog}" };
                    return false;
                }
            }
            // 生成 VS(WPO のみ)。G-Buffer/シャドウ depth/距離マップの per-material PSO が共有する。
            byte[]? vertexDxil = null;
            if (compiled.UsesVertexStage)
            {
                vertexDxil = CompileCached(ComposeVertexShaderSource(compiled), VertexEntryPoint, out string vertexLog);
                if (vertexDxil == null)
                {
                    errors = new[] { $"Material VS のコンパイルに失敗: {vertexLog}" };
                    return false;
                }
            }

            var opaqueWarnings = new List<string>(RtSourceWarnings(compiled));
            byte[]? opaqueSurfaceBake = CompileSurfaceBake(compiled, opaqueWarnings);
            result = new MaterialBakeResult
            {
                Compiled = compiled,
                ParamBlock = paramBlock,
                Parameters = parameters,
                Textures = textures,
                Collections = collections,
                SubsurfaceProfileOffset = subsurfaceProfileOffset,
                SurfaceBakeShader = opaqueSurfaceBake,
                PixelShader = dxil,
                ResolveShader = resolveDxil,
                ForwardShader = null,
                ShadowShader = shadowDxil,
                ShadowDistanceShader = shadowDistanceDxil,
                VisBufferMaskShader = visBufferMaskDxil,
                VertexShader = vertexDxil,
                SourceHash = AssetHash.OfStringHex(compiled.Source),
                Warnings = opaqueWarnings,
            };
            errors = Array.Empty<string>();
            return true;
        }

        /// <summary>
        /// レイトレースの所在の解析で形に合わなかった式の警告(RT ではベースカラー = 灰、マスク = 不透明になる。
        /// Docs/Design/RayTracing.md §2.1)。黙って別の値で描かないよう、cook の警告として見せる。
        /// </summary>
        private static List<string> RtSourceWarnings(SlangCompileResult compiled)
        {
            var warnings = new List<string>();
            if (!compiled.RtBaseColor.Supported)
            {
                warnings.Add($"レイトレースのベースカラーを表せない式です(RT のヒット面の焼きが済むまでは灰色): {compiled.RtBaseColor.Reason}");
            }
            if (compiled.BlendMode == MaterialBlendMode.Masked && !compiled.RtOpacity.Supported)
            {
                warnings.Add($"レイトレースのマスクを表せない式です(RT では不透明として当たります): {compiled.RtOpacity.Reason}");
            }
            return warnings;
        }

        /// <summary>
        /// レイトレのヒット面を焼く CS をコンパイルする(RtSurfaceBake.md)。失敗は警告にして null(マテリアル自体は使え、
        /// RT は解析の値に戻る)。焼きで中立の値になる文脈を読むなら、近似であることも警告に出す(§5)。
        /// </summary>
        private static byte[]? CompileSurfaceBake(SlangCompileResult compiled, List<string> warnings)
        {
            byte[]? dxil = CompileCached(ComposeSurfaceBakeShaderSource(compiled), SurfaceBakeEntryPoint, out string log);
            if (dxil == null)
            {
                warnings.Add($"RT のヒット面を焼く CS のコンパイルに失敗(RT は解析の値で描かれます): {log}");
                return null;
            }
            var approximated = new List<string>();
            SurfaceContextReads reads = compiled.ContextReads;
            if (reads.HasFlag(SurfaceContextReads.Time)) { approximated.Add("Time(焼いた時刻の値)"); }
            if (reads.HasFlag(SurfaceContextReads.VertexColor)) { approximated.Add("Vertex Color(1)"); }
            if (reads.HasFlag(SurfaceContextReads.WorldPosition)) { approximated.Add("World Position(原点)"); }
            if (reads.HasFlag(SurfaceContextReads.ViewDirection)) { approximated.Add("View Direction(+Z)"); }
            if (reads.HasFlag(SurfaceContextReads.Normal)) { approximated.Add("Vertex Normal(+Z)"); }
            if (reads.HasFlag(SurfaceContextReads.Object)) { approximated.Add("Object Position / Transform / Bounds / Per-Instance Random / Exposure(単位行列・0・露出 1)"); }
            if (reads.HasFlag(SurfaceContextReads.Uv0) && reads.HasFlag(SurfaceContextReads.Uv1)) { approximated.Add("UV0 と UV1 の両方(同じ座標で焼く)"); }
            if (approximated.Count > 0)
            {
                warnings.Add("RT のヒット面の焼きでは次の文脈を中立の値で評価します(近似): " + string.Join(", ", approximated));
            }
            return dxil;
        }

        /// <summary>解析結果 → product の所在 1 件(Supported でなければ status = 0)。</summary>
        private static ZenEditor.Generated.Cpp.MaterialProductRtSourceData ToRtSourceData(RtSourceAnalysis analysis)
        {
            if (!analysis.Supported)
            {
                return new ZenEditor.Generated.Cpp.MaterialProductRtSourceData
                {
                    Status = 0,
                    TextureIndex = 0xFF,
                    ConstantScale = new Vector3(1.0f, 1.0f, 1.0f),
                };
            }
            return new ZenEditor.Generated.Cpp.MaterialProductRtSourceData
            {
                Status = 1,
                TextureIndex = analysis.TextureIndex >= 0 ? (byte)analysis.TextureIndex : (byte)0xFF,
                TextureChannel = (byte)analysis.TextureChannel,
                UvSet = (byte)analysis.UvSet,
                FactorParameterId = analysis.FactorComponentCount > 0 ? ToAssetId(analysis.FactorParameterId) : default,
                FactorComponent = (byte)analysis.FactorComponent,
                FactorComponentCount = (byte)analysis.FactorComponentCount,
                ConstantScale = analysis.ConstantScale,
                VertexColor = analysis.VertexColor ? (byte)1 : (byte)0,
            };
        }

        /// <summary>焼き上がりを .znasset(product blob + bulk)として書き出す。</summary>
        public static void Write(
            string outputPath,
            AssetId assetId,
            AssetTypeId assetTypeId,
            MaterialBakeResult bake,
            byte[] paramBlock,
            IEnumerable<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures,
            IEnumerable<AssetId> imports)
        {
            // 可変チャンクは出現順に詰める(無し = 0xFFFFFFFF(範囲外=不在の既存規約)。Masked は従来どおり
            // shadow=3 / distance=4 / mask=5。Opaque+WPO は distance=3 / vertex=4 のように前詰めになる。
            // 半透明は pixel/resolve が不在なので param=0 / (WPO なら vertex=1) / forward が続き番号)。
            uint nextChunk = 1;
            uint pixelChunk = bake.PixelShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint resolveChunk = bake.ResolveShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint shadowChunk = bake.ShadowShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint shadowDistanceChunk = bake.ShadowDistanceShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint visBufferMaskChunk = bake.VisBufferMaskShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint vertexChunk = bake.VertexShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint forwardChunk = bake.ForwardShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint particleChunk = bake.ParticleShader != null ? nextChunk++ : 0xFFFFFFFFu;
            uint surfaceBakeChunk = bake.SurfaceBakeShader != null ? nextChunk++ : 0xFFFFFFFFu;
            var product = new ZenEditor.Generated.Cpp.MaterialProductWriter
            {
                SourceHash = bake.SourceHash,
                ParamBlockChunk = 0,
                PixelShaderChunk = pixelChunk,
                ResolveShaderChunk = resolveChunk,
                ForwardShaderChunk = forwardChunk,
                ParticleShaderChunk = particleChunk,
                SurfaceBakeShaderChunk = surfaceBakeChunk,
                // 焼きで中立の値になる文脈の印(C++ kMaterialSurfaceRead*。SurfaceContextReads と同じビット)。
                SurfaceContextReads = (byte)bake.Compiled.ContextReads,
                ShadowShaderChunk = shadowChunk,
                ShadowDistanceShaderChunk = shadowDistanceChunk,
                VisBufferMaskShaderChunk = visBufferMaskChunk,
                VertexShaderChunk = vertexChunk,
                BlendMode = (byte)bake.Compiled.BlendMode,
                // MaterialProduct::flags: bit0 = TwoSided / bit1 = UsesSubsurface(肌の拡散の分離が要る)/ bit2 = ResolveSrgbBaseColor
                // (このビルドのリゾルブはベースカラーを sRGB へ符号化して UAV に書く。C++ kMaterialProductFlagResolveSrgbBaseColor)/
                // bit3 = TranslucencyAfterDof(半透明を DOF / MB の後に合成。C++ kMaterialProductFlagTranslucencyAfterDof)。
                Flags = (byte)((bake.Compiled.TwoSided ? 1 : 0) | (bake.Compiled.UsesSubsurface ? 2 : 0) | 4
                    | (bake.Compiled.TranslucencyAfterDof ? 8 : 0)),
                // 真実はパラメータブロック(well-known Guid の "OpacityMaskClipValue" 行。インスタンスの
                // override 反映済み)。product 欄は生成 PS を使わない経路(シャドウ等)と診断表示用の複製。
                OpacityMaskClipValue = ReadClipValue(bake, paramBlock),
                // サブサーフェスのプロファイル(資産の参照 + ブロック内の枠番号の欄)。プロファイルは Hard import(下の imports)。
                SubsurfaceProfile = bake.Compiled.SubsurfaceProfile,
                // product は位置 + 1 で持つ(0 = 欄なし。C++ MaterialProduct::subsurfaceProfileOffsetPlusOne の注記)。
                SubsurfaceProfileOffsetPlusOne = bake.SubsurfaceProfileOffset == 0xFFFFFFFFu ? 0u : bake.SubsurfaceProfileOffset + 1u,
            };
            product.Textures.AddRange(textures);
            product.Parameters.AddRange(bake.Parameters);
            // Material Parameter Collection の参照表(コレクション資産は Hard import = 呼び側の imports に含める)。
            product.Collections.AddRange(bake.Collections);
            // レイトレースの所在([0] = ベースカラー / [1] = マスク / [2] = しきい値。C++ kMaterialRtSource*)。
            // インスタンスは親と同じ表なので同じ値。しきい値は well-known パラメータをそのまま動的係数として指す。
            product.RtSources.Add(ToRtSourceData(bake.Compiled.RtBaseColor));
            product.RtSources.Add(ToRtSourceData(bake.Compiled.RtOpacity));
            product.RtSources.Add(ToRtSourceData(bake.Compiled.BlendMode == MaterialBlendMode.Masked
                ? new RtSourceAnalysis
                {
                    Supported = true,
                    FactorParameterId = MaterialParameterIds.OpacityMaskClipValueId,
                    FactorComponentCount = 1,
                }
                : RtSourceAnalysis.Unsupported("Masked ではない")));
            byte[] payload = product.Build();

            var header = new AssetFileHeader
            {
                AssetId = assetId,
                AssetTypeId = assetTypeId,
                // native cooker と同じ流儀: 封筒の schemaVersion スロットには product の layout ハッシュを
                // 書く。検証の真実は ZPRB 内 productVersion=Open 照合で、ここは診断用。
                SchemaVersion = ZenEditor.Generated.Cpp.MaterialProductWriter.ProductVersion,
                IsProduct = true,
            };
            // 参照テクスチャをコンテナの ImportMap へ宣言する(cooked=Hard)。ランタイムの汎用ローダが
            // これを見て被参照アセットを自動ロードする(ResourceManager::LoadResource)。
            header.Imports.AddRange(imports
                .Concat(bake.Collections.Select(c => c.Collection))
                .Append(bake.Compiled.SubsurfaceProfile)
                .Where(id => id.IsValid)
                .Distinct()
                .Select(id => new AssetImport(id, AssetRefKind.Hard)));

            string? directory = Path.GetDirectoryName(outputPath);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }
            // DXIL チャンクは **CAS(内容アドレス共有ストア)**へ置く: 同一バイト列(親と同じ切替値の
            // インスタンス群・同一グラフ構造のマテリアル同士)は何個の product から参照されても
            // ディスク上 1 ファイル = インスタンス数に比例した DXIL 複製が消える。
            // パラメータブロックだけはインライン(インスタンスごとに固有・数十〜数百 B で共有価値なし)。
            var bulk = new List<AssetFile.BulkChunkData> { new(paramBlock, ContentAddressed: false) };
            if (bake.PixelShader != null)
            {
                bulk.Add(new(bake.PixelShader, ContentAddressed: true)); // Opaque/Masked のみ(pixelChunk)
            }
            if (bake.ResolveShader != null)
            {
                bulk.Add(new(bake.ResolveShader, ContentAddressed: true)); // Opaque/Masked のみ(resolveChunk)
            }
            if (bake.ShadowShader != null)
            {
                bulk.Add(new(bake.ShadowShader, ContentAddressed: true)); // Masked のみ(shadowChunk)
            }
            if (bake.ShadowDistanceShader != null)
            {
                bulk.Add(new(bake.ShadowDistanceShader, ContentAddressed: true)); // Masked または WPO(shadowDistanceChunk)
            }
            if (bake.VisBufferMaskShader != null)
            {
                bulk.Add(new(bake.VisBufferMaskShader, ContentAddressed: true)); // Masked のみ(visBufferMaskChunk)
            }
            if (bake.VertexShader != null)
            {
                bulk.Add(new(bake.VertexShader, ContentAddressed: true)); // WPO のみ(vertexChunk。生成 VS)
            }
            if (bake.ForwardShader != null)
            {
                bulk.Add(new(bake.ForwardShader, ContentAddressed: true)); // Translucent/Additive のみ(forwardChunk)
            }
            if (bake.ParticleShader != null)
            {
                bulk.Add(new(bake.ParticleShader, ContentAddressed: true)); // Translucent/Additive のみ(particleChunk。エフェクトの粒)
            }
            if (bake.SurfaceBakeShader != null)
            {
                bulk.Add(new(bake.SurfaceBakeShader, ContentAddressed: true)); // 全モード(surfaceBakeChunk。RT のヒット面の焼き)
            }
            // CAS の場所は「最終的にこのファイルが置かれるディレクトリ」= outputPath のディレクトリ
            // (atomic publish の temp も同ディレクトリ内で rename されるので一致する)。
            string casDirectory = Path.GetDirectoryName(outputPath) ?? string.Empty;
            File.WriteAllBytes(outputPath, AssetFile.ToBytes(header, payload, bulk, casDirectory));
        }

        /// <summary>
        /// マスクのクリップ値をパラメータブロックから読み戻す(well-known Guid の行。インスタンス cook では
        /// override 適用後のブロックが渡ってくるので、product 欄も override 反映値になる)。
        /// Opaque(行が無い)は既定 0.3333。
        /// </summary>
        private static float ReadClipValue(MaterialBakeResult bake, byte[] paramBlock)
        {
            AssetId clipId = ToAssetId(MaterialParameterIds.OpacityMaskClipValueId);
            foreach (ZenEditor.Generated.Cpp.MaterialProductParameterData parameter in bake.Parameters)
            {
                if (parameter.ParameterId == clipId
                    && parameter.OffsetInBlock + sizeof(float) <= paramBlock.Length)
                {
                    return BinaryPrimitives.ReadSingleLittleEndian(
                        paramBlock.AsSpan((int)parameter.OffsetInBlock, sizeof(float)));
                }
            }
            return 0.3333f;
        }

        /// <summary>
        /// 生成 GeneratedMaterialParams と同レイアウトのブロックを構築する(宣言順=パラメータ→テクスチャ)。
        /// テクスチャ欄は invalid(0xFFFFFFFF)で焼き、ランタイム(ResMaterial::PostLoad)が SRV へ解決して書き込む。
        ///
        /// <para>
        /// あわせてパラメータ表(Guid → ブロック内位置)を出す。**同一性は Guid、name は副索引**で、
        /// マテリアルインスタンスはこの表を引いて自分の override 値を offsetInBlock へ書く。
        /// </para>
        /// </summary>
        private static byte[] BuildParamBlock(
            SlangCompileResult compiled,
            out List<ZenEditor.Generated.Cpp.MaterialProductParameterData> parameters,
            out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures,
            out List<ZenEditor.Generated.Cpp.MaterialProductCollectionRefData> collections,
            out uint subsurfaceProfileOffset)
        {
            subsurfaceProfileOffset = 0xFFFFFFFFu;
            parameters = new List<ZenEditor.Generated.Cpp.MaterialProductParameterData>();
            textures = new List<ZenEditor.Generated.Cpp.MaterialProductTextureData>();
            collections = new List<ZenEditor.Generated.Cpp.MaterialProductCollectionRefData>();

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream);
            var parameterOffsets = new Dictionary<Guid, uint>();
            foreach (MaterialParameter parameter in compiled.Parameters)
            {
                int components = ComponentsOf(parameter.Type);
                parameterOffsets[parameter.Id] = (uint)stream.Position;
                parameters.Add(new ZenEditor.Generated.Cpp.MaterialProductParameterData
                {
                    ParameterId = ToAssetId(parameter.Id),
                    Name = parameter.Name,
                    OffsetInBlock = (uint)stream.Position,
                    ComponentCount = (uint)components,
                });
                // 生成 struct は自然パッキング(Material.slang の ByteAddressBuffer 契約)なので、
                // 使用成分をそのまま並べる(Float1=X のみ / Float4=XYZW)。
                for (int i = 0; i < components; i++)
                {
                    writer.Write(parameter.Value[i]);
                }
            }
            foreach (MaterialTextureBinding binding in compiled.Textures)
            {
                textures.Add(new ZenEditor.Generated.Cpp.MaterialProductTextureData
                {
                    OffsetInBlock = (uint)stream.Position,
                    Texture = binding.Texture,
                    ParameterId = ToAssetId(binding.Id),
                    Name = binding.Name,
                    // per-sample のサンプラ override(0=Inherit/1=Wrap/2=Clamp/3=Mirror)。実効値の解決は
                    // ランタイム bind 時(cook はテクスチャ asset を開かない = Reference 依存のまま)。
                    AddressOverride = (byte)binding.SamplerOverride,
                    AddressOverrideV = (byte)binding.SamplerOverrideV, // 0 = U と同じ
                    FilterOverride = (byte)binding.SamplerFilter,
                    // 欄の役割(読み込み中・欠落のときにランタイムが結線する既定テクスチャ)。
                    Kind = (byte)binding.Kind,
                    // 欄の次元(2D / キューブ)。ランタイムは資源の型と既定テクスチャをこれで選ぶ。
                    Dimension = (byte)binding.Dimension,
                    // 読む UV の出どころ(テクスチャストリーミングの見積もりが、メッシュのどの UV の密度を使うかを決める)。
                    UvSetMask = binding.UvSetMask,
                    // UV の倍率(タイリング): 定数の部分と、掛かるスカラのパラメータのブロック内の位置(インスタンスの上書きに追従する)。
                    UvScale = binding.UvScale,
                    UvScaleParamOffset = binding.UvScaleParameter != Guid.Empty
                        && parameterOffsets.TryGetValue(binding.UvScaleParameter, out uint scaleOffset) ? scaleOffset : 0xFFFFFFFFu,
                });
                writer.Write(0xFFFFFFFFu); // invalid = 未解決(定数のみで描く)
            }
            // Material Parameter Collection の参照欄(宣言順 = パラメータ → テクスチャ → コレクション)。
            // ランタイム(MaterialBindingCache)が「コレクションバッファ SRV + レジスタ index」を書く。invalid = 0 で読む。
            foreach (MaterialCollectionBinding binding in compiled.Collections)
            {
                collections.Add(new ZenEditor.Generated.Cpp.MaterialProductCollectionRefData
                {
                    OffsetInBlock = (uint)stream.Position,
                    Collection = binding.Collection,
                    ParameterName = binding.ParameterName,
                });
                writer.Write(0xFFFFFFFFu);
            }
            // サブサーフェスのプロファイルの枠番号の欄(生成 struct の末尾の `uint subsurfaceProfileSlot`)。
            // 既定 0 = 既定のプロファイル(枠 0)。ランタイム(MaterialBindingCache)が結線時にシーンの表の枠番号を書く。
            if (compiled.UsesSubsurfaceProfileSlot)
            {
                subsurfaceProfileOffset = (uint)stream.Position;
                writer.Write(0u);
            }
            if (stream.Length == 0)
            {
                writer.Write(0u); // 生成側の `uint _unused` と対応(空 struct を避ける)
            }
            return stream.ToArray();
        }

        public static int ComponentsOf(MaterialValueType type) => type switch
        {
            MaterialValueType.Float1 => 1,
            MaterialValueType.Float2 => 2,
            MaterialValueType.Float3 => 3,
            MaterialValueType.Float4 => 4,
            _ => 1,
        };

        /// <summary>
        /// C# の <see cref="Guid"/>(マテリアルパラメータ id)を native <c>zen::Guid</c>(u64×2)と
        /// 同一レイアウトの <see cref="AssetId"/> へ(先頭 8B=Low / 後続 8B=High のリトルエンディアン)。
        /// </summary>
        public static AssetId ToAssetId(Guid id)
        {
            Span<byte> bytes = stackalloc byte[16];
            _ = id.TryWriteBytes(bytes);
            return new AssetId(
                BinaryPrimitives.ReadUInt64LittleEndian(bytes[..8]),
                BinaryPrimitives.ReadUInt64LittleEndian(bytes[8..]));
        }

        private static byte[]? CompileCached(string source, string entryPoint, out string log)
            => CompileCached(source, entryPoint, MaterialCooker.SharedCacheStamp, out log);

        /// <summary>
        /// テスト/ツール用の継ぎ目: 生成済み compile 結果のピクセルシェーダを、指定 stamp のキャッシュ鍵で取得する。
        /// (「L1 を温めてから stamp だけ変えて旧 DXIL が返らない」を直接検証するため。)
        /// </summary>
        public static byte[]? CompilePixelShaderCached(SlangCompileResult compiled, string stamp, out string log)
            => CompileCached(ComposePixelShaderSource(compiled), PixelEntryPoint, stamp, out log);

        /// <summary>
        /// 中間キャッシュ(DXIL)の鍵 = この中間生成物に影響する入力すべて: 生成ソース(グラフ由来)+ エントリ +
        /// stamp(シェーダモジュール群+コンパイラ+cook 実装)。外側の再 cook 判定(BuildKey)に依存しない —
        /// 外側が再 cook を要求しても内側が古い結果を返せば意味がない(2026-09-27 監査)。L1/L2 とも同じ鍵。
        /// </summary>
        private static byte[]? CompileCached(string source, string entryPoint, string stamp, out string log)
        {
            if (s_flowCompileRequests.Value is { } counter)
            {
                Interlocked.Increment(ref counter[0]);
            }
            if (ShaderCache.TryGetValue((stamp, source, entryPoint), out byte[]? cached))
            {
                log = string.Empty;
                return cached;
            }
            // 同じ鍵のコンパイルが進行中なら、その結果を待って受け取る(並行に来た cook が同じソースを重ねてコンパイルしない。
            // Bistro の cold で 7 種類の DXIL に対してコンパイラが 55 回起動していた。Docs/Design/MaterialInstance.md §0)。
            // 待つのは cook のスレッドだが、コンパイルは cook の枠や他の待ちを必要としないので待ち合いにはならない。
            var key = (stamp, source, entryPoint);
            var compile = new Lazy<(byte[]? Dxil, string Log)>(
                () => CompileUncached(source, entryPoint, stamp), LazyThreadSafetyMode.ExecutionAndPublication);
            Lazy<(byte[]? Dxil, string Log)> running = InFlightCompiles.GetOrAdd(key, compile);
            try
            {
                (byte[]? dxil, string compileLog) = running.Value;
                log = compileLog;
                return dxil;
            }
            finally
            {
                InFlightCompiles.TryRemove(new KeyValuePair<(string, string, string), Lazy<(byte[]? Dxil, string Log)>>(key, running));
            }
        }

        private static long s_compilerLaunches;

        // この非同期の流れ(呼び出し元とその継続)で受けたシェーダの要求の数。null = 数えない。テストが「この処理はシェーダを
        // 要求しない」を確かめるため(キャッシュ命中も数える = キャッシュの温まり具合や他のテストの並行実行に左右されない)。
        private static readonly AsyncLocal<long[]?> s_flowCompileRequests = new();

        /// <summary>
        /// この流れ(呼び出し元のスレッドとその非同期の継続)で受けたシェーダの要求(<c>CompileCached</c> の呼び出し。キャッシュ命中を含む)を
        /// 数え始める。戻り値の関数が数を返す。テスト用(Docs/Design/MaterialInstance.md §6)。
        /// </summary>
        public static Func<long> CountShaderRequestsInThisFlow()
        {
            var counter = new long[1];
            s_flowCompileRequests.Value = counter;
            return () => Interlocked.Read(ref counter[0]);
        }

        /// <summary>このプロセスでシェーダコンパイラを実際に起動した回数(キャッシュと合流で省いた分は数えない。テスト・計測用)。</summary>
        public static long CompilerLaunches => Interlocked.Read(ref s_compilerLaunches);

        // 進行中のコンパイル(鍵 → 結果)。終わったら取り除く(結果の再利用は ShaderCache の役。失敗は残さない = 次で再試行)。
        private static readonly ConcurrentDictionary<(string Stamp, string Source, string Entry), Lazy<(byte[]? Dxil, string Log)>> InFlightCompiles = new();

        /// <summary>L2(ディスク)→ 実コンパイル。結果を L1/L2 に置く。<see cref="CompileCached(string, string, string, out string)"/> の合流の中で 1 回だけ走る。</summary>
        private static (byte[]? Dxil, string Log) CompileUncached(string source, string entryPoint, string stamp)
        {
            string log;
            // 合流の実行役になった時点で L1 を見直す(L1 を見てから合流表に登録するまでの間に、同じ鍵の別の実行役が
            // コンパイルを終えて表から取り除いた場合に、同じコンパイルを繰り返さない)。
            if (ShaderCache.TryGetValue((stamp, source, entryPoint), out byte[]? alreadyCompiled))
            {
                return (alreadyCompiled, string.Empty);
            }
            // L2 = ディスク永続キャッシュ(Intermediate/DerivedCache/Slang)。キーは
            // 「コンパイラ/ZnShaders 内容(SharedCacheStamp)+ エントリ + 生成ソース」の内容アドレス。
            // プロセスを跨いでも(エディタ再起動・親編集での全インスタンス再 cook でも)
            // 実 slangc 起動は distinct なソースの数だけ = cook コストがインスタンス数に比例しない。
            string? diskPath = DiskCachePath(source, entryPoint, stamp);
            if (diskPath != null && File.Exists(diskPath))
            {
                try
                {
                    byte[] fromDisk = File.ReadAllBytes(diskPath);
                    ShaderCache[(stamp, source, entryPoint)] = fromDisk;
                    return (fromDisk, string.Empty);
                }
                catch (IOException)
                {
                    // 読み失敗は miss 扱い(再コンパイルで自己修復)
                }
            }
            Interlocked.Increment(ref s_compilerLaunches);
            byte[]? dxil = new MaterialPixelShaderCompiler().Compile(source, entryPoint, out log);
            if (dxil != null)
            {
                ShaderCache[(stamp, source, entryPoint)] = dxil;
                if (diskPath != null)
                {
                    WriteDiskCache(diskPath, dxil);
                }
            }
            return (dxil, log);
        }

        /// <summary>
        /// ディスクキャッシュのパス(2 文字シャーディング。DerivedDataCache と同じ規約)。
        /// EditorPaths 未構成(単体テスト等)や SharedCacheStamp 不明はキャッシュ無効(null)。
        /// </summary>
        private static string? DiskCachePath(string source, string entryPoint, string stamp)
        {
            // EditorPaths 未構成(ヘッドレス単体テスト等)は相対パスへ漏らさずメモリキャッシュのみにする。
            if (string.IsNullOrEmpty(ZenEditor.Core.EditorPaths.EngineDir) && !ZenEditor.Core.EditorPaths.HasProject)
            {
                return null;
            }
            if (stamp == "unavailable")
            {
                return null; // コンパイラ環境が特定できない = キーが立たない
            }
            string key = AssetHash.OfStringHex(stamp + "\n" + entryPoint + "\n" + source);
            string root = Path.Combine(ZenEditor.Core.EditorPaths.CookCacheDir, "DerivedCache", "Slang");
            return Path.Combine(root, key[..2], key + ".dxil");
        }

        private static void WriteDiskCache(string path, byte[] bytes)
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
                File.WriteAllBytes(temp, bytes);
                try
                {
                    File.Move(temp, path, overwrite: false);
                }
                catch (IOException) when (File.Exists(path))
                {
                    File.Delete(temp); // 並行書き込みの敗者(内容は同一)
                }
            }
            catch (IOException)
            {
                // キャッシュ書き込み失敗は無害(次回また miss するだけ)
            }
        }

        /// <summary>生成マテリアルを MeshMaterial テンプレートへ差し込んだ PS ソースを組み立てる。</summary>
        private static string ComposePixelShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.Material;");
            sb.Append(compiled.Source); // import ZnShaders.Scene.ZenMaterial; + GeneratedMaterialParams + GeneratedMaterial
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            // SV_IsFrontFace を渡す: TwoSided(PSO cull None)の裏面で法線を反転するのはこの値(既定 PS と同じ形)。
            sb.AppendLine($"GBufferOut {PixelEntryPoint}(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)");
            sb.AppendLine("{");
            sb.AppendLine($"    return MeshMaterialPixelStage<{compiled.MaterialTypeName}>(input, isFrontFace);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// シャドウ depth 用 PS ソースを組み立てる(Masked のみ)。MeshMaterialShadowPixelStage は
        /// マスク評価(evalSurface 冒頭の discard)だけを行い、何も出力しない。VS は G-Buffer と同じ
        /// VsMeshGBufferMaterial を共用する(b1 = ライト viewProj の差し替え規約)。
        /// </summary>
        private static string ComposeShadowShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.Material;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"void {ShadowEntryPoint}(MeshVsOut input)");
            sb.AppendLine("{");
            sb.AppendLine($"    MeshMaterialShadowPixelStage<{compiled.MaterialTypeName}>(input);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// ポイントライト距離マップ用 PS ソースを組み立てる(Masked のみ)。マスク discard 後、
        /// PsShadowDistance と同じ正規化距離(length/range)を R16F へ返す。パス定数(b2)は
        /// C++ 側が既存の gShadowDistanceCB ミラーで充填する(レイアウト一致)。
        /// </summary>
        private static string ComposeShadowDistanceShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.Material;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"float {ShadowDistanceEntryPoint}(MeshVsOut input) : SV_Target0");
            sb.AppendLine("{");
            sb.AppendLine($"    return MeshMaterialShadowDistancePixelStage<{compiled.MaterialTypeName}>(input);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// VisBuffer マスクラスタ用 PS ソースを組み立てる(Masked のみ)。エンジン MS
        /// (MsVisBufferRasterMasked)が出力した UV varying からマスクを評価し、抜け画素を discard、
        /// 通過画素は payload(R32_UINT)を書く。マスク評価は**ここで 1 回だけ**(リゾルブは評価しない)。
        /// </summary>
        private static string ComposeVisBufferMaskShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.VisBufferRasterMask;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"uint {VisBufferMaskEntryPoint}(VisBufferMaskVertex vertex, VisBufferMaskPrimitive primitive) : SV_Target0");
            sb.AppendLine("{");
            sb.AppendLine($"    return VisBufferMaskPixelStage<{compiled.MaterialTypeName}>(vertex, primitive);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// 生成 VS(WPO)ソースを組み立てる。MeshMaterialVertexStage&lt;GeneratedMaterial&gt; が evalVertex の
        /// オブジェクト空間オフセットを頂点位置へ足す。b1 は viewProj しか読まないので、G-Buffer(カメラ)/
        /// シャドウ depth(ライト viewProj)/距離マップ(面ごとの viewProj)の全 PSO で共有できる。
        /// </summary>
        private static string ComposeVertexShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.Material;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"vertex\")]");
            sb.AppendLine($"MeshVsOut {VertexEntryPoint}(uint vertexId : SV_VertexID)");
            sb.AppendLine("{");
            sb.AppendLine($"    return MeshMaterialVertexStage<{compiled.MaterialTypeName}>(vertexId);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// 半透明 forward 用 PS ソースを組み立てる(Translucent/Additive のみ)。
        /// MeshMaterialForwardLitPixelStage は premultiplied(rgb = (照明 + emissive)×opacity)で
        /// HDR color+alpha を返す。additive はソースに焼かれる(alpha 0 出力の差だけ。
        /// ブレンドステートは PSO 側で共通 = TranslucentForward 1 path)。
        /// </summary>
        private static string ComposeForwardShaderSource(SlangCompileResult compiled, bool additive)
        {
            var sb = new StringBuilder();
            // lit の forward 段(不透明と同じ式で照らす。LitTranslucency.md)。
            sb.AppendLine("import ZnShaders.Shading.ForwardTranslucent;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            // SV_IsFrontFace を渡す: 両面の半透明(PSO cull None)の裏面で法線を反転する(G-Buffer の PS と同じ規約)。
            sb.AppendLine($"float4 {ForwardEntryPoint}(MeshVsOut input, bool isFrontFace : SV_IsFrontFace) : SV_Target0");
            sb.AppendLine("{");
            sb.AppendLine($"    return MeshMaterialForwardLitPixelStage<{compiled.MaterialTypeName}>(input, isFrontFace, {(additive ? "true" : "false")});");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// エフェクトの粒用 PS ソースを組み立てる(Translucent/Additive のみ。EffectSystem.md §3-2)。
        /// EffectParticleMaterialPixelStage は粒の b0(Passes/EffectSprite と共有)でパラメータを読み、evalSurface の前に
        /// 粒の色を詰める(Particle Color ノード)。出力の契約は半透明 forward と同じ(premultiplied・Additive は alpha 0)。
        /// </summary>
        private static string ComposeParticleShaderSource(SlangCompileResult compiled, bool additive)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Effects.EffectParticleMaterial;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"float4 {ParticleEntryPoint}(EffectParticleVsOut input) : SV_Target0");
            sb.AppendLine("{");
            sb.AppendLine($"    return EffectParticleMaterialPixelStage<{compiled.MaterialTypeName}>(input, {(additive ? "true" : "false")});");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// デカール用 PS ソースを組み立てる。エンジンテンプレート(DecalMaterialPixelStage)が箱の投影・フェード・G-Buffer への合成を持ち、
        /// 生成マテリアルは表面の値だけを返す。書く出力の組(コンパイラがつないだピンから決めた値)を引数に焼く。
        /// </summary>
        private static string ComposeDecalShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.DecalMaterial;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"DecalPsOut {DecalEntryPoint}(DecalVsOut input)");
            sb.AppendLine("{");
            sb.AppendLine($"    return DecalMaterialPixelStage<{compiled.MaterialTypeName}>(input, {(int)compiled.DecalWrites}u);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// SingleLayerWater 用 PS ソースを組み立てる。エンジンテンプレート(OceanWaterPixelStage)が
        /// 幾何・屈折・ライティングを持ち、生成マテリアル(IWaterMaterial)は水の物性だけを返す。
        /// </summary>
        private static string ComposeWaterShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.WaterMaterial;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            // 水パスは深度 + velocity を書く(WaterPsOut = SV_Target0 色 / SV_Target1 velocity)。
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"WaterPsOut {WaterEntryPoint}(WaterVsOut input)");
            sb.AppendLine("{");
            sb.AppendLine($"    return OceanWaterPixelStage<{compiled.MaterialTypeName}>(input);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        /// <summary>
        /// 同じ生成マテリアルを VisBufferResolve テンプレートへ差し込んだリゾルブ CS ソースを組み立てる
        /// (VisBuffer をデコードしてインターポラントを復元し、同一の evalSurface で G-Buffer を UAV で書く)。
        /// numthreads はテンプレートの kVisBufferResolveGroupSize(64 = 16 quad。コンピュート微分の 1D quad 配置)と一致させる。
        /// </summary>
        private static string ComposeSurfaceBakeShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.MaterialSurfaceBake;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[numthreads(8, 8, 1)]");
            sb.AppendLine("[shader(\"compute\")]");
            sb.AppendLine($"void {SurfaceBakeEntryPoint}(uint3 dispatchThreadId : SV_DispatchThreadID)");
            sb.AppendLine("{");
            sb.AppendLine($"    MaterialSurfaceBakeComputeStage<{compiled.MaterialTypeName}>(dispatchThreadId.xy);");
            sb.AppendLine("}");
            return sb.ToString();
        }

        private static string ComposeResolveShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.VisBufferResolve;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[numthreads(64, 1, 1)]");
            sb.AppendLine("[shader(\"compute\")]");
            sb.AppendLine($"void {ResolveEntryPoint}(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)");
            sb.AppendLine("{");
            sb.AppendLine($"    VisBufferResolveComputeStage<{compiled.MaterialTypeName}>(groupId.x, groupThreadId.x);");
            sb.AppendLine("}");
            return sb.ToString();
        }
    }
}
