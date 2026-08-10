using System;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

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

        public required byte[] PixelShader { get; init; }

        public required byte[] ResolveShader { get; init; }

        /// <summary>
        /// シャドウ depth 用 PS(マスク評価+discard のみ)。**Masked のときだけ**非 null。
        /// Opaque は null = product にチャンク自体が載らない(bulk 3 本のまま不変)。
        /// </summary>
        public required byte[]? ShadowShader { get; init; }

        /// <summary>ポイントライト距離マップ用 PS(マスク discard + 正規化距離出力)。Masked のみ非 null。</summary>
        public required byte[]? ShadowDistanceShader { get; init; }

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

        // VisBuffer マテリアルリゾルブのエントリ(VisBufferResolve テンプレートへ同じ GeneratedMaterial を差し込む)。
        public const string ResolveEntryPoint = "PsMaterialResolve";

        // シャドウ depth 用エントリ(Masked のみ。MeshMaterialShadowPixelStage = マスク評価+discard)。
        public const string ShadowEntryPoint = "PsMaterialShadow";

        // ポイントライト距離マップ用エントリ(Masked のみ。マスク discard + R16F 正規化距離)。
        public const string ShadowDistanceEntryPoint = "PsMaterialShadowDistance";

        // VisBuffer マスクラスタ用エントリ(Masked のみ。VisBufferRasterMask テンプレートへ差し込む)。
        public const string VisBufferMaskEntryPoint = "PsMaterialVisBufferMask";

        // 生成ソース+エントリ → DXIL のメモ。同じ親から作られたインスタンスを複数焼くとき、
        // 生成ソースは全て同一(パラメータ値はソースに焼かれない)なので slangc 起動が 1 回で済む。
        private static readonly ConcurrentDictionary<(string Source, string Entry), byte[]> ShaderCache = new();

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
                out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures);

            byte[]? dxil = CompileCached(ComposePixelShaderSource(compiled), PixelEntryPoint, out string log);
            if (dxil == null)
            {
                errors = new[] { $"Material PS のコンパイルに失敗: {log}" };
                return false;
            }
            byte[]? resolveDxil = CompileCached(ComposeResolveShaderSource(compiled), ResolveEntryPoint, out string resolveLog);
            if (resolveDxil == null)
            {
                errors = new[] { $"Material resolve PS のコンパイルに失敗: {resolveLog}" };
                return false;
            }
            // シャドウ depth / ポイントライト距離マップ用 PS は Masked のときだけ焼く
            // (Opaque の bulk 構成は 3 本のまま不変)。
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
                shadowDistanceDxil = CompileCached(
                    ComposeShadowDistanceShaderSource(compiled), ShadowDistanceEntryPoint, out string distanceLog);
                if (shadowDistanceDxil == null)
                {
                    errors = new[] { $"Material shadow distance PS のコンパイルに失敗: {distanceLog}" };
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

            result = new MaterialBakeResult
            {
                Compiled = compiled,
                ParamBlock = paramBlock,
                Parameters = parameters,
                Textures = textures,
                PixelShader = dxil,
                ResolveShader = resolveDxil,
                ShadowShader = shadowDxil,
                ShadowDistanceShader = shadowDistanceDxil,
                VisBufferMaskShader = visBufferMaskDxil,
                SourceHash = AssetHash.OfStringHex(compiled.Source),
            };
            errors = Array.Empty<string>();
            return true;
        }

        /// <summary>焼き上がりを .znasset(product blob + bulk)として書き出す。</summary>
        public static void Write(
            string outputPath,
            AssetId assetId,
            uint assetTypeId,
            MaterialBakeResult bake,
            byte[] paramBlock,
            IEnumerable<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures,
            IEnumerable<AssetId> imports)
        {
            var product = new ZenEditor.Generated.Cpp.MaterialProductWriter
            {
                SourceHash = bake.SourceHash,
                ParamBlockChunk = 0,
                PixelShaderChunk = 1,
                ResolveShaderChunk = 2,
                // シャドウ depth / 距離マップ用 PS(Masked のみ 4・5 本目)。無し = 0xFFFFFFFF(範囲外=不在の既存規約)。
                ShadowShaderChunk = bake.ShadowShader != null ? 3u : 0xFFFFFFFFu,
                ShadowDistanceShaderChunk = bake.ShadowDistanceShader != null ? 4u : 0xFFFFFFFFu,
                VisBufferMaskShaderChunk = bake.VisBufferMaskShader != null ? 5u : 0xFFFFFFFFu,
                BlendMode = (byte)bake.Compiled.BlendMode,
                // 真実はパラメータブロック(well-known Guid の "OpacityMaskClipValue" 行。インスタンスの
                // override 反映済み)。product 欄は生成 PS を使わない経路(シャドウ等)と診断表示用の複製。
                OpacityMaskClipValue = ReadClipValue(bake, paramBlock),
            };
            product.Textures.AddRange(textures);
            product.Parameters.AddRange(bake.Parameters);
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
                .Where(id => id.IsValid)
                .Distinct()
                .Select(id => new AssetImport(id, AssetRefKind.Hard)));

            string? directory = Path.GetDirectoryName(outputPath);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }
            var bulk = new List<byte[]> { paramBlock, bake.PixelShader, bake.ResolveShader };
            if (bake.ShadowShader != null)
            {
                bulk.Add(bake.ShadowShader); // chunk 3(Masked のみ)
            }
            if (bake.ShadowDistanceShader != null)
            {
                bulk.Add(bake.ShadowDistanceShader); // chunk 4(Masked のみ。shadow と常に対で焼かれる)
            }
            if (bake.VisBufferMaskShader != null)
            {
                bulk.Add(bake.VisBufferMaskShader); // chunk 5(Masked のみ。VisBuffer マスクラスタ PS)
            }
            File.WriteAllBytes(outputPath, AssetFile.ToBytes(header, payload, bulk.ToArray()));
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
            out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures)
        {
            parameters = new List<ZenEditor.Generated.Cpp.MaterialProductParameterData>();
            textures = new List<ZenEditor.Generated.Cpp.MaterialProductTextureData>();

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream);
            foreach (MaterialParameter parameter in compiled.Parameters)
            {
                int components = ComponentsOf(parameter.Type);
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
                });
                writer.Write(0xFFFFFFFFu); // invalid = 未解決(定数のみで描く)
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
        {
            if (ShaderCache.TryGetValue((source, entryPoint), out byte[]? cached))
            {
                log = string.Empty;
                return cached;
            }
            byte[]? dxil = new MaterialPixelShaderCompiler().Compile(source, entryPoint, out log);
            if (dxil != null)
            {
                ShaderCache[(source, entryPoint)] = dxil;
            }
            return dxil;
        }

        /// <summary>生成マテリアルを MeshMaterial テンプレートへ差し込んだ PS ソースを組み立てる。</summary>
        private static string ComposePixelShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.Material;");
            sb.Append(compiled.Source); // import ZnShaders.Scene.ZenMaterial; + GeneratedMaterialParams + GeneratedMaterial
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"GBufferOut {PixelEntryPoint}(MeshVsOut input)");
            sb.AppendLine("{");
            sb.AppendLine($"    return MeshMaterialPixelStage<{compiled.MaterialTypeName}>(input);");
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
        /// 同じ生成マテリアルを VisBufferResolve テンプレートへ差し込んだリゾルブ PS ソースを組み立てる
        /// (VisBuffer をデコードしてインターポラントを復元し、同一の evalSurface で G-Buffer を書く)。
        /// </summary>
        private static string ComposeResolveShaderSource(SlangCompileResult compiled)
        {
            var sb = new StringBuilder();
            sb.AppendLine("import ZnShaders.Shading.VisBufferResolve;");
            sb.Append(compiled.Source);
            sb.AppendLine();
            sb.AppendLine("[shader(\"pixel\")]");
            sb.AppendLine($"GBufferOut {ResolveEntryPoint}(VisBufferResolveVsOut input)");
            sb.AppendLine("{");
            sb.AppendLine($"    return VisBufferResolvePixelStage<{compiled.MaterialTypeName}>(input);");
            sb.AppendLine("}");
            return sb.ToString();
        }
    }
}
