using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// マテリアル(.material)をランタイム消費形式へ cook する。
    ///
    /// グラフを <see cref="SlangMaterialCompiler"/> で lower → 生成 Slang を MeshMaterial テンプレートへ
    /// 差し込んだ PS を <c>Zen-ShaderCompiler</c> で DXIL 化し、パラメータブロック(既定値焼き込み)と
    /// 共に znasset の bulk へ格納する。payload は product blob('ZPRB'。C++ <c>MaterialProduct</c> から生成された
    /// <c>MaterialProductWriter</c>)= メタ(SourceHash/チャンク index/テクスチャ表)のみ。
    ///
    /// パラメータ値はソースに焼かれない(<see cref="SlangMaterialCompiler"/> がリフト済み)ため、
    /// **値の編集は SourceHash を変えず、グラフ構造の編集だけが再コンパイル/新 PSO になる**。
    /// パラメータブロックのレイアウトは生成 GeneratedMaterialParams と同じ自然パッキング
    /// (float=4B / float2=8B / float3=12B / float4=16B / テクスチャ=uint 4B、宣言順)。
    /// </summary>
    public sealed class MaterialCooker : AssetCooker<MaterialAsset>
    {
        // MeshMaterial.slang(テンプレート)へ差し込む PS エントリ。C++ MaterialShaderCache が PSO 化する。
        private const string PixelEntryPoint = "PsMaterial";
        // VisBuffer マテリアルリゾルブのエントリ(VisBufferResolve テンプレートへ同じ GeneratedMaterial を差し込む)。
        private const string ResolveEntryPoint = "PsMaterialResolve";

        // 出力形式の版(内容ハッシュ相当)。resolve PS 追加(v3)のような cook 出力の変更時に上げる =
        // 既存 cooked が全て自動再 cook される。**エンジン側の共有シェーダモジュール(ZenMaterial /
        // Material / VisBufferResolve)を変えた時も必ず上げる**(cook キーはマテリアル資産ハッシュ+これだけで、
        // エンジンシェーダのソースを含まない)。
        // v4: SurfaceContext に解析的スクリーン微分(uv0Ddx/Ddy 等)追加+UV 未接続サンプルを SampleGrad 化。
        // v5: 透視補正バリセントリックを near またぎ耐性のロバスト版(clip 空間 Cramer)へ置換
        //     (VisBufferBarycentric モジュール分離)。旧式は w<=0 頂点で法線/UV/深度が破綻していた。
        // v6: 頂点フォーマットを量子化(20B: 位置 fp32 / 法線 oct-snorm16 / UV half)。resolve が
        //     共有デコード ZnShaders.Scene.MeshVertex 経由で読むようになった(VRAM/帯域 37.5% 削減)。
        // v7: リゾルブ PS にバケット早期棄却(FetchResolveSlotRecord = 最小ロードで担当判定 → 他バケットは
        //     頂点フェッチ前に discard)。タイル分類+NaN quad kill(VS/CS)はエンジン側のみで cook 非依存。
        // v8: **エンジン共有シェーダモジュール(Shaders/Private/ZnShaders/**.slang)の内容ハッシュを
        //     CacheStamp へ合成**。cook が DXIL へ焼き込むモジュール(VisBufferResolve/MeshletGpuScene/
        //     MeshVertex 等)を変えると自動で全マテリアルが再 cook される = v3〜v7 で繰り返した
        //     「手動 bump 忘れ → 旧 resolve DXIL とのデータ契約ズレで法線/UV 破綻・GPU クラッシュ」を
        //     構造的に封じる。手動版号は cook 出力形式そのもの(bulk 構成等)の変更用に残す。
        public override string CacheStamp => s_cacheStamp.Value;

        private static readonly Lazy<string> s_cacheStamp = new(ComputeCacheStamp);

        private static string ComputeCacheStamp()
        {
            // v9: payload を ZTBS → product blob('ZPRB'。MaterialProduct。AssetSystemV2 N5)へ移行。
            //     ランタイムは ProductBlobView で読む(ZTBS 読みは削除済み=旧 cooked はこの bump で再 cook)。
            const string version = "9";
            // モジュールルート = Zen-ShaderCompiler が import を解決するのと同じ Shaders/Private 配下。
            // パスファイル(Passes/)は import 不可能(cook 産物に焼かれない)ので対象外 = 過剰再 cook を防ぐ。
            string? shaderSourceDirectory = SlangValidator.FindShaderSourceDirectory();
            string? modulesDirectory = shaderSourceDirectory != null
                ? Path.Combine(shaderSourceDirectory, "ZnShaders") : null;
            if (modulesDirectory == null || !Directory.Exists(modulesDirectory))
            {
                // シェーダソースが見つからない環境では Compile 自体が失敗する(IsAvailable=false)ため、
                // ここは版号のみへ縮退してよい(誤った安定キーで stale を生まない: cook が走らない)。
                return version;
            }
            using var sha = SHA256.Create();
            foreach (string file in Directory.EnumerateFiles(modulesDirectory, "*.slang", SearchOption.AllDirectories)
                .OrderBy(f => Path.GetRelativePath(modulesDirectory, f), StringComparer.Ordinal))
            {
                byte[] pathBytes = Encoding.UTF8.GetBytes(Path.GetRelativePath(modulesDirectory, file).Replace('\\', '/'));
                sha.TransformBlock(pathBytes, 0, pathBytes.Length, null, 0);
                byte[] content = File.ReadAllBytes(file);
                sha.TransformBlock(content, 0, content.Length, null, 0);
            }
            sha.TransformFinalBlock(Array.Empty<byte>(), 0, 0);
            return $"{version}-{Convert.ToHexString(sha.Hash!)[..16]}";
        }

        public MaterialCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(MaterialAsset asset, AssetCookContext context)
        {
            // 1) グラフ → 生成 Slang(パラメータ/テクスチャのレイアウト込み)。
            SlangCompileResult compiled = new SlangMaterialCompiler().Compile(asset.ToGraph());
            if (compiled.HasErrors)
            {
                return AssetCookResult.Fail(compiled.Diagnostics
                    .Where(d => d.Severity == DiagnosticSeverity.Error)
                    .Select(d => $"Material graph: {d.Message}")
                    .ToArray());
            }

            // 2) パラメータブロック構築(既定値焼き込み)+ テクスチャ参照表(product writer の要素型を直接組む)。
            byte[] paramBlock = BuildParamBlock(compiled, out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures);

            // 3) テンプレートへ差し込んだ PS を DXIL へコンパイル(G-Buffer 直描き + VisBuffer リゾルブの 2 本)。
            var shaderCompiler = new MaterialPixelShaderCompiler();
            string pixelSource = ComposePixelShaderSource(compiled);
            byte[]? dxil = shaderCompiler.Compile(pixelSource, PixelEntryPoint, out string log);
            if (dxil == null)
            {
                return AssetCookResult.Fail($"Material PS のコンパイルに失敗: {log}");
            }
            string resolveSource = ComposeResolveShaderSource(compiled);
            byte[]? resolveDxil = shaderCompiler.Compile(resolveSource, ResolveEntryPoint, out string resolveLog);
            if (resolveDxil == null)
            {
                return AssetCookResult.Fail($"Material resolve PS のコンパイルに失敗: {resolveLog}");
            }

            // 4) メタデータ(product blob。C++ MaterialProduct 宣言から生成された writer)+
            //    bulk(パラメータブロック / DXIL×2)を znasset へ。
            var product = new ZenEditor.Generated.Cpp.MaterialProductWriter
            {
                SourceHash = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(compiled.Source))),
                ParamBlockChunk = 0,
                PixelShaderChunk = 1,
                ResolveShaderChunk = 2,
            };
            product.Textures.AddRange(textures);
            byte[] payload = product.Build();

            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = 3, // v3 = ResolveShaderChunk 追加(VisBuffer マテリアルリゾルブ)
                IsProduct = true,
            };
            // 参照テクスチャをコンテナの ImportMap へ宣言する(cooked=Hard)。ランタイムの汎用ローダが
            // これを見て被参照アセットを自動ロードする(ResourceManager::LoadResource)。
            header.Imports.AddRange(compiled.Textures
                .Select(t => t.Texture)
                .Where(id => id.IsValid)
                .Select(id => new AssetImport((AssetId)id, AssetRefKind.Hard))
                .Distinct());

            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }
            File.WriteAllBytes(context.OutputPath,
                AssetFile.ToBytes(header, payload, new[] { paramBlock, dxil, resolveDxil }));

            // 5) cooked が参照するテクスチャを依存として宣言する。cook-on-resolve(SceneSync)がこれを辿って
            //    依存の RegisterAssetPath も送る(ランタイムの Guid→SRV 解決に必要)。
            IReadOnlyList<AssetId> dependencies = compiled.Textures
                .Select(t => t.Texture)
                .Where(id => id.IsValid)
                .Distinct()
                .ToArray();
            IReadOnlyList<string> warnings = compiled.Diagnostics
                .Where(d => d.Severity == DiagnosticSeverity.Warning)
                .Select(d => d.Message)
                .ToArray();
            return AssetCookResult.Ok(dependencies, warnings.ToArray());
        }

        /// <summary>
        /// 生成 GeneratedMaterialParams と同レイアウトのブロックを構築する(宣言順=パラメータ→テクスチャ)。
        /// テクスチャ欄は invalid(0xFFFFFFFF)で焼き、ランタイム(ResMaterial::PostLoad)が SRV へ解決して書き込む。
        /// </summary>
        private static byte[] BuildParamBlock(
            SlangCompileResult compiled, out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures)
        {
            textures = new List<ZenEditor.Generated.Cpp.MaterialProductTextureData>();

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream);
            foreach (MaterialParameter parameter in compiled.Parameters)
            {
                // 現状パラメータノードはスカラのみ(値は先頭成分。ベクタ型パラメータ導入時に成分値へ拡張する)。
                int components = parameter.Type switch
                {
                    MaterialValueType.Float1 => 1,
                    MaterialValueType.Float2 => 2,
                    MaterialValueType.Float3 => 3,
                    MaterialValueType.Float4 => 4,
                    _ => 1,
                };
                writer.Write(parameter.Value);
                for (int i = 1; i < components; i++)
                {
                    writer.Write(0.0f);
                }
            }
            foreach (MaterialTextureBinding binding in compiled.Textures)
            {
                textures.Add(new ZenEditor.Generated.Cpp.MaterialProductTextureData
                {
                    OffsetInBlock = (uint)stream.Position,
                    Texture = new ZenEditor.Generated.Cpp.ZProductGuid(binding.Texture.Low, binding.Texture.High),
                });
                writer.Write(0xFFFFFFFFu); // invalid = 未解決(定数のみで描く)
            }
            if (stream.Length == 0)
            {
                writer.Write(0u); // 生成側の `uint _unused` と対応(空 struct を避ける)
            }
            return stream.ToArray();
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
