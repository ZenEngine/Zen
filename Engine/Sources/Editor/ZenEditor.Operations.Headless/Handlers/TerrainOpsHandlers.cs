using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Image;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Terrain;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// 地形 op 群(ProceduralLandscape.md §13.12)の共通部。ハンドラは 1 操作 1 本で、zen.exe でもエディタでも同じものが走る
    /// (アセットの取得と確定は <see cref="IAssetEditHost"/>。エディタでは開いている実体へ当てて dirty・Undo 1 段・表示への通知・保存)。
    /// </summary>
    internal static class TerrainOpsShared
    {
        /// <summary>地形は開いている実体を直接書き換えてよい(Terrain パネル・ブラシが同じ実体を編集し、通知で表示が追従する)。</summary>
        public static readonly AssetOpenOptions Open = new()
        {
            Kind = "Terrain",
            NotFoundHint = "Use assets.find --type Terrain to look up the virtual path.",
            AllowOpenSession = true,
        };

        public static IReadOnlyList<TerrainAttributeDto> ToDtos(TerrainAttributeTable table)
        {
            var list = new List<TerrainAttributeDto>();
            foreach (TerrainAttribute a in table.Attributes)
            {
                list.Add(new TerrainAttributeDto(a.Name, a.Kind.ToString(), a.Slot, a.SlotCount, a.Default, a.Description ?? string.Empty));
            }
            return list;
        }

        public static IReadOnlyList<TerrainLayerDto> ToDtos(List<TerrainOps.LayerDto> layers)
        {
            var list = new List<TerrainLayerDto>();
            foreach (TerrainOps.LayerDto l in layers)
            {
                list.Add(new TerrainLayerDto(l.Id, l.Name, l.Kind, l.Visible, l.Locked, l.HeightAlpha, l.HeightUnit, l.WeightAlpha, l.Order));
            }
            return list;
        }

        public static IReadOnlyList<TerrainFieldRowDto> ToDtos(List<TerrainFieldRowOps.RowDto> rows)
        {
            var list = new List<TerrainFieldRowDto>();
            foreach (TerrainFieldRowOps.RowDto r in rows)
            {
                list.Add(new TerrainFieldRowDto(r.Id, r.Field, r.Kind, r.Name, r.Visible, r.Locked, r.Source, r.InMin, r.InMax, r.OutMin, r.OutMax, r.Order));
            }
            return list;
        }

        public static (byte[]? Gray, int W, int H) LoadGray(string? path)
        {
            if (string.IsNullOrWhiteSpace(path))
            {
                return (null, 0, 0);
            }
            if (!File.Exists(path))
            {
                throw new OperationException($"image not found: {path}", OperationExitCode.InvalidArguments);
            }
            byte[] bytes = File.ReadAllBytes(path);
            if (!PngDecoder.TryDecode(bytes, out DecodedImage? image) || image == null)
            {
                throw new OperationException($"not a PNG: {path}", OperationExitCode.InvalidArguments);
            }
            byte[] rgba = image.ToRgba8();
            var gray = new byte[image.Width * image.Height];
            for (int i = 0; i < gray.Length; i++)
            {
                gray[i] = rgba[i * 4]; // R チャンネル(グレースケール PNG は R=G=B)
            }
            return (gray, image.Width, image.Height);
        }

        public static int ComponentIndex(string? component) =>
            string.Equals(component, "y", StringComparison.OrdinalIgnoreCase) ? 1 : 0;

        /// <summary>
        /// スタック(Field の行 / 編集層)を書き換えて確定する共通の流れ: 前を写す → 書き換え(失敗したら前へ戻す = 開いている実体を
        /// 中途半端に残さない)→ 変わっていれば確定(Undo = 前へ / Redo = 後へ)。戻り値 = 保存したか。
        /// </summary>
        public static async Task<bool> MutateStackAsync(AssetEdit<TerrainAsset> edit, string label, bool save, Func<TerrainAsset, bool> mutate,
            OperationContext context)
        {
            TerrainAsset asset = edit.Asset;
            TerrainStackSnapshot before = TerrainStackSnapshot.Capture(asset);
            bool changed;
            try
            {
                changed = mutate(asset);
            }
            catch
            {
                before.Restore(asset);
                throw;
            }
            if (!changed)
            {
                return false;
            }
            TerrainStackSnapshot after = TerrainStackSnapshot.Capture(asset);
            // この変更で地形から外れた bulk(消した行 / 層・差し替えた手描き)は、保存でファイルから消える前に読み込んでおく(Undo が中身を戻せるように)。
            before.PinBulksNotIn(after);
            after.PinBulksNotIn(before);
            return await edit.CommitAsync(new AssetCommit(label)
            {
                Save = save,
                Undo = () => before.Restore(asset),
                Redo = () => after.Restore(asset),
            }, context.Cancellation).ConfigureAwait(true);
        }
    }

    /// <summary><c>terrain.attributes</c>: プロジェクトの属性表(アセットではなくプロジェクトのファイル。保存で Changed が出てパネル・ブラシが追従する)。</summary>
    internal sealed class TerrainAttributesHandler : IOperationHandler<TerrainAttributesRequest, TerrainAttributesResponse>
    {
        public Task<TerrainAttributesResponse> HandleAsync(TerrainAttributesRequest request, OperationContext context)
        {
            bool changed;
            TerrainAttributeTable table;
            try
            {
                changed = TerrainOps.EditAttributes(request.Set, request.Add, request.Kind, request.Slot, request.Default, request.Remove, out table);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments);
            }
            if (changed)
            {
                TerrainAttributes.Save(table);
            }
            return Task.FromResult(new TerrainAttributesResponse(TerrainOpsShared.ToDtos(table), TerrainAttributes.SourceFilePath, changed));
        }
    }

    /// <summary><c>terrain.biomes</c>: プロジェクトのバイオーム表の一覧 / 編集(ProceduralLandscape.md §5.1)。</summary>
    internal sealed class TerrainBiomesHandler : IOperationHandler<TerrainBiomesRequest, TerrainBiomesResponse>
    {
        public Task<TerrainBiomesResponse> HandleAsync(TerrainBiomesRequest request, OperationContext context)
        {
            bool changed;
            TerrainBiomeTable table;
            try
            {
                changed = TerrainOps.EditBiomes(request.Set, request.Add, request.Id, request.Color, request.Description, request.Remove, request.Attribute, out table);
                if (changed)
                {
                    TerrainBiomes.Save(table);
                }
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "terrain.attributes lists the Id attributes that can store biomes." };
            }
            int layer = table.TryResolveStorage(TerrainAttributes.Current, out int resolved) ? resolved : -1;
            var dtos = new List<TerrainBiomeDto>();
            foreach (BiomeDefinition b in table.Biomes)
            {
                dtos.Add(new TerrainBiomeDto(b.Name, b.Id, b.Color, b.Description));
            }
            return Task.FromResult(new TerrainBiomesResponse(table.Attribute, layer, dtos, TerrainBiomes.FilePath, changed));
        }
    }

    internal sealed class TerrainPaintHandler(IAssetEditHost host) : IOperationHandler<TerrainPaintRequest, TerrainPaintResponse>
    {
        public async Task<TerrainPaintResponse> HandleAsync(TerrainPaintRequest request, OperationContext context)
        {
            // 画像の読み込みは開く前に、ワーカーで済ませる(エディタではこの op は UI スレッドで呼ばれる。開いてから確定までは await しない)。
            (byte[]? gray, int w, int h) = string.IsNullOrWhiteSpace(request.Image)
                ? (null, 0, 0)
                : await Task.Run(() => TerrainOpsShared.LoadGray(request.Image), context.Cancellation).ConfigureAwait(true);
            AssetEdit<TerrainAsset> edit = await host.OpenAsync<TerrainAsset>(request.AssetPath, TerrainOpsShared.Open, context.Cancellation).ConfigureAwait(true);
            TerrainOps.PaintResult? result = null;
            bool saved = await TerrainOpsShared.MutateStackAsync(edit, "Terrain Paint (operation)", !request.NoSave, asset =>
            {
                try
                {
                    double? value = TerrainOps.ResolvePaintValue(request.Attribute, request.Value, request.Biome);
                    result = TerrainOps.Paint(asset, TerrainAttributes.Current, request.Attribute, TerrainOpsShared.ComponentIndex(request.Component),
                        gray, w, h, value.HasValue ? (float)value.Value : null, request.Mode, request.Rect, request.FlipY);
                }
                catch (InvalidOperationException e)
                {
                    throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "terrain.attributes lists the attribute names; --value 0..1 or --image <png>." };
                }
                return true;
            }, context).ConfigureAwait(true);
            return new TerrainPaintResponse(request.AssetPath, result!.Attribute, result.Slot, result.Touched, result.Width, result.Height, saved, host.Name);
        }
    }

    internal sealed class TerrainLayersHandler(IAssetEditHost host) : IOperationHandler<TerrainLayersRequest, TerrainLayersResponse>
    {
        public async Task<TerrainLayersResponse> HandleAsync(TerrainLayersRequest request, OperationContext context)
        {
            AssetEdit<TerrainAsset> edit = await host.OpenAsync<TerrainAsset>(request.AssetPath, TerrainOpsShared.Open, context.Cancellation).ConfigureAwait(true);
            List<string> changed = new();
            bool saved = await TerrainOpsShared.MutateStackAsync(edit, "Terrain Layers (operation)", !request.NoSave, asset =>
            {
                try
                {
                    changed = TerrainOps.EditLayers(asset, request.AddPaint, request.Set, request.Visible, request.Locked, request.Alpha, request.Unit,
                        request.WeightAlpha, request.Rename, request.Remove);
                }
                catch (InvalidOperationException e)
                {
                    throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Run terrain.layers <asset> without options to list layer names and ids." };
                }
                return changed.Count > 0;
            }, context).ConfigureAwait(true);
            return new TerrainLayersResponse(request.AssetPath, TerrainOpsShared.ToDtos(TerrainOps.ListLayers(edit.Asset)), changed, saved, host.Name);
        }
    }

    /// <summary>terrain.field-rows(Field のスタックの行。TerrainFields.md §3)。</summary>
    internal sealed class TerrainFieldRowsHandler(IAssetEditHost host) : IOperationHandler<TerrainFieldRowsRequest, TerrainFieldRowsResponse>
    {
        public async Task<TerrainFieldRowsResponse> HandleAsync(TerrainFieldRowsRequest request, OperationContext context)
        {
            AssetEdit<TerrainAsset> edit = await host.OpenAsync<TerrainAsset>(request.AssetPath, TerrainOpsShared.Open, context.Cancellation).ConfigureAwait(true);
            List<string> changed = new();
            bool saved = await TerrainOpsShared.MutateStackAsync(edit, "Terrain Field Rows (operation)", !request.NoSave, asset =>
            {
                try
                {
                    changed = TerrainFieldRowOps.Apply(asset, TerrainAttributes.Current, new TerrainFieldRowOps.Edit(
                        request.Attribute, request.AddPaint, request.AddReference, request.Set, request.Visible, request.Locked, request.Rename,
                        request.InMin, request.InMax, request.OutMin, request.OutMax, request.Remove, request.MoveUp, request.MoveDown));
                }
                catch (InvalidOperationException e)
                {
                    throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Run terrain.field-rows <asset> without options to list the rows and ids." };
                }
                return changed.Count > 0;
            }, context).ConfigureAwait(true);
            IReadOnlyList<TerrainFieldRowDto> rows;
            try
            {
                rows = TerrainOpsShared.ToDtos(TerrainFieldRowOps.List(edit.Asset, TerrainAttributes.Current, request.Attribute));
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments);
            }
            return new TerrainFieldRowsResponse(request.AssetPath, rows, changed, saved, host.Name);
        }
    }

    /// <summary>
    /// <c>terrain.sample</c>: 保存済みのファイルを in-proc で cook して読む(読み取り専用。エディタの未保存の変更は含まない)。
    /// </summary>
    internal sealed class TerrainSampleHandler(IContentMount mount, AssetSerializer serializer) : IOperationHandler<TerrainSampleRequest, TerrainSampleResponse>
    {
        public Task<TerrainSampleResponse> HandleAsync(TerrainSampleRequest request, OperationContext context)
        {
            (_, string real, AssetFileHeader header) = AssetEditPaths.Resolve(mount, request.AssetPath, typeof(TerrainAsset), TerrainOpsShared.Open);
            if (serializer.Read(real) is not TerrainAsset asset)
            {
                throw AssetEditPaths.WrongType(request.AssetPath, typeof(TerrainAsset), TerrainOpsShared.Open);
            }
            var points = new List<(float X, float Z)>();
            foreach (double[] point in request.Points)
            {
                if (point is not { Length: 2 or 3 })
                {
                    throw new OperationException("each point is [x, z] (or [x, y, z]) in world meters", OperationExitCode.InvalidArguments)
                        { Hint = "JSON: [[120.5, 64], [200, 80]]. CLI: \"120.5,64;200,80\"." };
                }
                points.Add(((float)point[0], (float)point[^1]));
            }
            float tx = 0, ty = 0, tz = 0;
            if (request.Translation is { Length: > 0 } translation)
            {
                if (translation.Length != 3)
                {
                    throw new OperationException("translation expects [x, y, z]", OperationExitCode.InvalidArguments);
                }
                tx = (float)translation[0];
                ty = (float)translation[1];
                tz = (float)translation[2];
            }
            if (!TerrainCookInProcess.IsAvailable(out string? error))
            {
                throw new OperationException(error ?? "terrain cook host not available") { Hint = "Build the engine tools (Zen-TerrainCookHost.dll under binaries/tools)." };
            }
            string dir = Path.Combine(EditorPaths.IntermediateDir, "TerrainOps");
            Directory.CreateDirectory(dir);
            string cooked = Path.Combine(dir, header.AssetId + ".sample.cooked.znasset");
            var log = new List<string>();
            int code = TerrainCookInProcess.Cook(real, cooked, log);
            foreach (string line in log) { context.Info(line); }
            if (code != 0)
            {
                throw new OperationException($"terrain cook failed (code {code})") { Hint = "See the diagnostics; the asset may lack a heightmap." };
            }
            List<TerrainOps.SampleResult> samples = TerrainOps.Sample(asset, TerrainAttributes.Current, real, cooked, points, tx, ty, tz);
            var dtos = new List<TerrainSampleDto>();
            foreach (TerrainOps.SampleResult s in samples)
            {
                dtos.Add(new TerrainSampleDto(s.X, s.Z, s.Height, s.Attributes));
            }
            return Task.FromResult(new TerrainSampleResponse(request.AssetPath, dtos, cooked));
        }
    }
}
