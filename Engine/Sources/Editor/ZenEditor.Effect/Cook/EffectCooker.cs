using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Effect.Cook
{
    /// <summary>
    /// Effect を cook する: <see cref="EffectCompiler"/>(検査 + カーネル生成 + 実コンパイル)→ <c>EffectProduct</c>(ZPRB)+
    /// DXIL の bulk chunk(CAS。同じカーネルは Effect をまたいで共有される)。エラーが 1 つでもあれば cook は失敗する。
    /// </summary>
    public sealed class EffectCooker : AssetCooker<EffectAsset>
    {
        /// <summary>
        /// 変換閉包 = この cooker のコード + 検索パス配下の .slang 一式(取り決め・骨格とその推移的な import)+ モジュールのソース
        /// + コンパイラ。どれかが変われば再 cook される。エディタは長く動くので毎回求める(ファイルごとのハッシュは
        /// <see cref="EffectSourceStamp"/> が (時刻, サイズ) で覚えているので、変わっていなければ読み直さない)。
        /// </summary>
        public override string CacheStamp => ComputeCacheStamp();

        private static readonly Lazy<string> s_toolAnchors = new(() => ToolManifest.Compute(
            assemblyAnchors:
            [
                typeof(EffectCooker),
                typeof(AssetSerializer),
                typeof(ZenEditor.Mathematics.Vector4),
                typeof(ZenEditor.Primitives.AssetId),
            ],
            toolFiles: [],
            string.Empty));

        private static string ComputeCacheStamp()
        {
            string? compiler = EffectShaderCompiler.FindShaderCompiler();
            string? shaders = EffectShaderCompiler.FindShaderSourceDirectory();
            string? modules = EffectModuleLibrary.FindEngineModulesDirectory();
            if (compiler == null || shaders == null)
            {
                return "unavailable";
            }
            return string.Join("|",
                s_toolAnchors.Value,
                EffectSourceStamp.HashFile(compiler),
                EffectSourceStamp.HashDirectory(shaders),
                modules != null ? EffectSourceStamp.HashDirectory(modules) : "no-modules");
        }

        private readonly IAssetTypeRegistry _types;

        public EffectCooker(IAssetTypeRegistry types) : base(types) => _types = types;

        public override AssetCookResult Cook(EffectAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            // 参照先は焼き込む(Include 依存): OpenDependencySource で開く = 参照先を直すとこの Effect も再 cook される。
            // ランタイムは参照先を別にロードしない(ドライバが消費した Id を product の ImportMap から外す)。
            var serializer = new AssetSerializer(_types);
            EffectReferenceResolver resolve = EffectReferenceResolvers.FromPaths(id => context.OpenDependencySource(id), serializer);
            EffectCompileResult? result = CookToFile(
                asset, src.AssetId, src.AssetTypeId, Path.GetFileNameWithoutExtension(context.AssetFilePath), context.OutputPath,
                EffectModuleLibrary.Load(), out string? failure, resolveReference: resolve);
            if (result == null)
            {
                return AssetCookResult.Fail(failure ?? "cook failed");
            }
            if (result.HasErrors)
            {
                return AssetCookResult.Fail(result.Diagnostics
                    .Where(d => d.Severity == EffectDiagnosticSeverity.Error).Select(d => d.ToString()).ToArray());
            }
            string[] warnings = result.Diagnostics
                .Where(d => d.Severity == EffectDiagnosticSeverity.Warning).Select(d => d.ToString()).ToArray();
            return AssetCookResult.Ok(warnings);
        }

        /// <summary>
        /// 資産(メモリ上の中身)を cook して <paramref name="outputPath"/> へ書く。エラーがあれば書かずに結果だけ返す。
        /// 通常の cook と、エディタのライブプレビュー(未保存の編集を一時ファイルに焼いてランタイムへ登録し直す)が共有する。
        /// シェーダ実コンパイルはソースが同じならプロセス内キャッシュに当たる(値だけの編集はコンパイルし直さない)。
        /// null = コンパイラが無い(<paramref name="failure"/>)。取り消されたら <see cref="OperationCanceledException"/>(何も書かない)。
        /// </summary>
        public static EffectCompileResult? CookToFile(
            EffectAsset asset, AssetId assetId, AssetTypeId assetTypeId, string name, string outputPath,
            EffectModuleLibrary library, out string? failure, System.Threading.CancellationToken cancellationToken = default,
            EffectReferenceResolver? resolveReference = null)
        {
            failure = null;
            var compiler = new EffectCompiler(library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                failure = "Zen-ShaderCompiler.exe または Engine/Shaders/Private が見つかりません。";
                return null;
            }
            EffectCompileResult result = compiler.Compile(asset, name, new EffectCompileOptions
            {
                CancellationToken = cancellationToken,
                ResolveReference = resolveReference,
                SelfId = assetId,
            });
            if (result.HasErrors)
            {
                return result;
            }
            cancellationToken.ThrowIfCancellationRequested(); // 取り消されたら書かない

            var bulk = new List<AssetFile.BulkChunkData>();
            EffectProductWriter writer = Build(asset, result, bulk);
            var header = new AssetFileHeader
            {
                AssetId = assetId,
                AssetTypeId = assetTypeId,
                SchemaVersion = EffectProductWriter.ProductVersion,
                IsProduct = true,
            };
            // Part のマテリアルを Hard で宣言する(ランタイムの汎用ローダが Effect と一緒にロードし、エディタの
            // cook-on-resolve もこの行から依存のパス登録を送る)。参照から展開した Part のマテリアルも含む。
            // マテリアルとメッシュ(Mesh Renderer)を Hard で宣言する。
            header.Imports.AddRange(HardImports(result).Select(id => new AssetImport(id, AssetRefKind.Hard)));
            string? directory = Path.GetDirectoryName(outputPath);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }
            File.WriteAllBytes(outputPath, AssetFile.ToBytes(header, writer.Build(), bulk, directory ?? string.Empty));
            return result;
        }

        /// <summary>
        /// 産物が Hard 参照する資産(有効な Renderer のマテリアルとメッシュ。参照から展開した Part の分も)。ImportMap と、
        /// ライブプレビューの依存のパス登録(ランタイムは未登録の Hard 依存があると Effect ごと使えない)が使う。
        /// </summary>
        public static IReadOnlyList<AssetId> HardImports(EffectCompileResult result) => result.Parts
            .SelectMany(p => p.Plan.Part.Renderers)
            .Where(r => r.Enabled)
            .Where(r => r.Kind != EffectRendererKind.WaterDisplacement) // マテリアルを使わない
            .SelectMany(r => new[] { r.Material.Value, r.Kind == EffectRendererKind.Mesh ? r.Mesh.Value : default })
            .Where(id => id.IsValid)
            .Distinct()
            .ToList();

        /// <summary>コンパイル結果 → product writer と bulk 列(ファイル I/O なし。テストが共有する)。</summary>
        public static EffectProductWriter Build(EffectAsset asset, EffectCompileResult result, List<AssetFile.BulkChunkData> bulk)
        {
            uint AddChunk(byte[] dxil)
            {
                bulk.Add(new AssetFile.BulkChunkData(dxil, ContentAddressed: true));
                return (uint)(bulk.Count - 1);
            }
            var w = new EffectProductWriter
            {
                BoundsMin = result.BoundsMin,
                BoundsMax = result.BoundsMax,
            };

            for (int partIndex = 0; partIndex < result.Parts.Count; partIndex++)
            {
                EffectPartCompileResult part = result.Parts[partIndex];
                EffectPartPlan plan = part.Plan;
                EffectReferencePlacement? placement = part.Placement;
                ZenEditor.Mathematics.Matrix44f local = placement?.LocalToParent ?? ZenEditor.Mathematics.Matrix44f.Identity;
                uint paramOffset = (uint)w.Bytes.Count;
                w.Bytes.AddRange(plan.ParamBlob);
                uint Kernel(string entry) => part.Kernels.TryGetValue(entry, out byte[]? dxil) ? AddChunk(dxil) : NoChunk;
                uint Display(string name) =>
                    plan.FindAttribute(name) is { IsDisplayed: true } a ? (uint)a.DisplayOffset : NoOffset;
                uint Stored(string name) =>
                    plan.FindAttribute(name) is { IsStored: true } a ? (uint)a.StoredOffset : NoOffset;

                w.Parts.Add(new EffectProductPartData
                {
                    // 参照から展開した Part は「参照の Id × 参照先の Part の Id」(同じ参照先を 2 回参照しても別の Part)。
                    Id = ToAssetId(placement != null ? Combine(placement.Reference.Id, plan.Part.Id) : plan.Part.Id),
                    SeedSalt = placement?.SeedSalt ?? 0u,
                    InputBase = placement?.InputBase ?? 0u,
                    // 列(軸 X / Y / Z・位置)をそのまま運ぶ(ランタイムは Matrix44f::FromColumns)。
                    PlacementAxisX = local.Column0.XYZ,
                    PlacementAxisY = local.Column1.XYZ,
                    PlacementAxisZ = local.Column2.XYZ,
                    PlacementPosition = local.Column3.XYZ,
                    Capacity = (uint)plan.Capacity,
                    ParticleBufferBytes = (uint)plan.ParticleBufferBytes,
                    DisplayBufferBytes = (uint)plan.DisplayBufferBytes,
                    ListBufferBytes = (uint)plan.ListBufferBytes,
                    ParamOffset = paramOffset,
                    ParamSize = (uint)plan.ParamBlob.Length,
                    UpdateChunk = Kernel(EffectCodeGenerator.EntryUpdate),
                    InitChunk = Kernel(EffectCodeGenerator.EntryInit),
                    EvaluateChunk = Kernel(EffectCodeGenerator.EntryEvaluate),
                    DisplayPosition = Display(EffectStandardAttributes.Position),
                    DisplayColor = Display(EffectStandardAttributes.Color),
                    DisplaySize = Display(EffectStandardAttributes.Size),
                    DisplayRotation = Display(EffectStandardAttributes.SpriteRotation),
                    DisplayVelocity = Display(EffectStandardAttributes.Velocity),
                    DisplaySubUV = Display(EffectStandardAttributes.SubUVIndex),
                    // Ribbon Renderer の並べ替えが読む保存属性(UniqueId は常に保存。RibbonId は書く module があるときだけ)。
                    StoredUniqueId = Stored(EffectStandardAttributes.UniqueId),
                    StoredRibbonId = Stored(EffectStandardAttributes.RibbonId),
                    DisplayLitColor = Display(EffectStandardAttributes.LitColor),
                });
                // Renderer(EffectSystem.md §3-2): 有効なものだけ、Part の並び順 = 描画順。part = この product 内の Part 番号。
                // Mesh Renderer は Part 内で indexed draw の引数の枠(drawSlot)を順に使う(上限は解析が確かめる)。
                uint meshSlot = 0;
                foreach (EffectRenderer renderer in plan.Part.Renderers.Where(r => r.Enabled))
                {
                    bool isMesh = renderer.Kind == EffectRendererKind.Mesh;
                    if (renderer.Kind == EffectRendererKind.WaterDisplacement)
                    {
                        // 水面変位(River.md §11): 欄を流用する。Facing = 形、UvTiles = 振幅(m)、SizeScale = 半径の倍率(泡は専用欄 WaterFoam)。
                        // マテリアル・ソート・ライティングは使わない。
                        w.Renderers.Add(new EffectProductRendererData
                        {
                            Part = (uint)partIndex,
                            Kind = (uint)renderer.Kind,
                            Facing = (uint)renderer.WaterProfile,
                            SubUVColumns = 1,
                            SubUVRows = 1,
                            SizeScale = Math.Max(renderer.SizeScale, 0f),
                            UvTiles = renderer.WaterAmplitude,
                            WaterFoam = renderer.WaterFoam,
                        });
                        continue;
                    }
                    w.Renderers.Add(new EffectProductRendererData
                    {
                        Part = (uint)partIndex,
                        Kind = (uint)renderer.Kind,
                        Facing = isMesh ? (uint)renderer.Orientation : (uint)renderer.Facing,
                        Material = renderer.Material.Value,
                        Mesh = isMesh ? renderer.Mesh.Value : default,
                        DrawSlot = isMesh ? meshSlot++ : 0u,
                        SoftFadeDistance = Math.Max(renderer.SoftFade, 0f),
                        SubUVColumns = (uint)Math.Max(1, renderer.SubUVColumns),
                        SubUVRows = (uint)Math.Max(1, renderer.SubUVRows),
                        SizeScale = Math.Max(renderer.SizeScale, 0f),
                        Lit = (uint)renderer.Lighting,
                        SortByDepth = renderer.SortByDepth && renderer.Kind != EffectRendererKind.Ribbon ? 1u : 0u,
                        UvTiles = renderer.Kind == EffectRendererKind.Ribbon ? Math.Max(renderer.RibbonUvTiles, 0f) : 1f,
                    });
                }
            }

            // ゲームへ公開する Input は親の分だけ(参照先の Input は親の Input か定数で結び付ける。EffectSystem.md §1-1)。
            foreach (EffectInputPlan input in result.Inputs)
            {
                w.Inputs.Add(new EffectProductInputData
                {
                    NameHash = NameHash(input.Input.Name),
                    Type = (uint)input.Input.Type,
                    Offset = (uint)input.Offset,
                    DefaultX = input.Input.Default.X,
                    DefaultY = input.Input.Default.Y,
                    DefaultZ = input.Input.Default.Z,
                    DefaultW = input.Input.Default.W,
                });
            }
            w.InputBlockBytes = (uint)result.InputBlockBytes;
            w.InputInitial.AddRange(result.InputInitial);
            foreach (EffectInputCopy copy in result.InputCopies)
            {
                w.InputCopies.Add(new EffectProductInputCopyData { Source = copy.Source, Destination = copy.Destination });
            }
            w.ChannelCount = (uint)result.ChannelCount;
            w.ChannelCapacity = w.ChannelCount > 0 ? (uint)Math.Max(asset.ChannelCapacity, 1) : 0u;
            w.MaxGeneration = (uint)Math.Max(asset.MaxGeneration, 0);
            return w;
        }

        private static ZenEditor.Primitives.AssetId ToAssetId(Guid guid)
        {
            // AssetId.TryParse と同じ変換(Guid のバイト列 → low/high)。
            return ZenEditor.Primitives.AssetId.Parse(guid.ToString());
        }

        /// <summary>2 つの Guid から決まる Guid(バイトごとの FNV-1a を 2 本。並びが違えば別の値)。</summary>
        private static Guid Combine(Guid a, Guid b)
        {
            Span<byte> bytes = stackalloc byte[32];
            a.TryWriteBytes(bytes[..16]);
            b.TryWriteBytes(bytes[16..]);
            ulong h1 = 14695981039346656037ul, h2 = 1099511628211ul ^ 0x9E3779B97F4A7C15ul;
            foreach (byte x in bytes)
            {
                h1 = (h1 ^ x) * 1099511628211ul;
                h2 = (h2 ^ x) * 0x100000001B3ul + 0x9E37ul;
            }
            Span<byte> result = stackalloc byte[16];
            BitConverter.TryWriteBytes(result[..8], h1);
            BitConverter.TryWriteBytes(result[8..], h2);
            return new Guid(result);
        }

        public const uint NoChunk = 0xFFFFFFFFu;
        public const uint NoOffset = 0xFFFFFFFFu;

        /// <summary>Input 名のハッシュ(FNV-1a 32。C++ の EffectInputNameHash と同じ)。</summary>
        public static uint NameHash(string name)
        {
            uint h = 2166136261u;
            foreach (byte b in Encoding.UTF8.GetBytes(name))
            {
                h ^= b;
                h *= 16777619u;
            }
            return h;
        }
    }
}
