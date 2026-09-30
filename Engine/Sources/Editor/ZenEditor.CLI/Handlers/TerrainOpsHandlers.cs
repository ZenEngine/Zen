using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Image;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Terrain;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>headless の地形 op 群(ProceduralLandscape.md §13.12)の共通部: アセットの読み書きと属性表。エディタが生きていれば書きは委譲される(EditorOwnsWrites)。</summary>
    internal static class TerrainOpsFiles
    {
        public static (TerrainAsset Asset, string RealPath, AssetFileHeader Header) Read(IContentMount mount, AssetSerializer serializer, string assetPath)
        {
            if (!mount.TryResolve(assetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"terrain asset not found: {assetPath}", OperationExitCode.InvalidArguments)
                    { Hint = "Use assets.find --type Terrain to look up the virtual path." };
            }
            if (serializer.Read(real) is not TerrainAsset terrain)
            {
                throw new OperationException($"not a Terrain asset: {assetPath}", OperationExitCode.InvalidArguments);
            }
            return (terrain, real, header);
        }

        public static void Write(AssetSerializer serializer, TerrainAsset asset, string real, AssetFileHeader header) =>
            File.WriteAllBytes(real, serializer.Write(asset, header.AssetId, header.EditorMetadata));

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

        /// <summary>属性表の編集(TerrainOps.EditAttributes)。不正は OperationException(InvalidArguments)。</summary>
        public static bool ApplyAttributesEdit(TerrainAttributesRequest request, out TerrainAttributeTable table)
        {
            try
            {
                return TerrainOps.EditAttributes(request.Set, request.Add, request.Kind, request.Slot, request.Default, request.Remove, out table);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments);
            }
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
    }

    internal sealed class TerrainAttributesHandler : IOperationHandler<TerrainAttributesRequest, TerrainAttributesResponse>
    {
        public Task<TerrainAttributesResponse> HandleAsync(TerrainAttributesRequest request, OperationContext context)
        {
            bool changed = TerrainOpsFiles.ApplyAttributesEdit(request, out TerrainAttributeTable table);
            if (changed)
            {
                TerrainAttributes.Save(table);
            }
            return Task.FromResult(new TerrainAttributesResponse(TerrainOpsFiles.ToDtos(table), TerrainAttributes.SourceFilePath, changed));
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

    internal sealed class TerrainPaintHandler(IContentMount mount, AssetSerializer serializer) : IOperationHandler<TerrainPaintRequest, TerrainPaintResponse>
    {
        public Task<TerrainPaintResponse> HandleAsync(TerrainPaintRequest request, OperationContext context)
        {
            (TerrainAsset asset, string real, AssetFileHeader header) = TerrainOpsFiles.Read(mount, serializer, request.AssetPath);
            (byte[]? gray, int w, int h) = TerrainOpsFiles.LoadGray(request.Image);
            TerrainOps.PaintResult result;
            try
            {
                double? value = TerrainOps.ResolvePaintValue(request.Attribute, request.Value, request.Biome);
                result = TerrainOps.Paint(asset, TerrainAttributes.Current, request.Attribute, TerrainOpsFiles.ComponentIndex(request.Component),
                    gray, w, h, value.HasValue ? (float)value.Value : null, request.Mode, request.Rect, request.FlipY);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "terrain.attributes lists the attribute names; --value 0..1 or --image <png>." };
            }
            bool saved = false;
            if (!request.NoSave)
            {
                TerrainOpsFiles.Write(serializer, asset, real, header);
                saved = true;
            }
            return Task.FromResult(new TerrainPaintResponse(request.AssetPath, result.Attribute, result.Slot, result.Touched, result.Width, result.Height, saved, "headless"));
        }
    }

    internal sealed class TerrainLayersHandler(IContentMount mount, AssetSerializer serializer) : IOperationHandler<TerrainLayersRequest, TerrainLayersResponse>
    {
        public Task<TerrainLayersResponse> HandleAsync(TerrainLayersRequest request, OperationContext context)
        {
            (TerrainAsset asset, string real, AssetFileHeader header) = TerrainOpsFiles.Read(mount, serializer, request.AssetPath);
            List<string> changed = TerrainLayersEdit.Apply(asset, request);
            bool saved = false;
            if (changed.Count > 0 && !request.NoSave)
            {
                TerrainOpsFiles.Write(serializer, asset, real, header);
                saved = true;
            }
            return Task.FromResult(new TerrainLayersResponse(request.AssetPath, TerrainOpsFiles.ToDtos(TerrainOps.ListLayers(asset)), changed, saved, "headless"));
        }
    }

    /// <summary>terrain.field-rows(Field のスタックの行。TerrainFields.md §3)。</summary>
    internal sealed class TerrainFieldRowsHandler(IContentMount mount, AssetSerializer serializer) : IOperationHandler<TerrainFieldRowsRequest, TerrainFieldRowsResponse>
    {
        public Task<TerrainFieldRowsResponse> HandleAsync(TerrainFieldRowsRequest request, OperationContext context)
        {
            (TerrainAsset asset, string real, AssetFileHeader header) = TerrainOpsFiles.Read(mount, serializer, request.AssetPath);
            List<string> changed = TerrainFieldRowsEdit.Apply(asset, request);
            bool saved = false;
            if (changed.Count > 0 && !request.NoSave)
            {
                TerrainOpsFiles.Write(serializer, asset, real, header);
                saved = true;
            }
            return Task.FromResult(new TerrainFieldRowsResponse(request.AssetPath, TerrainFieldRowsEdit.List(asset, request.Attribute), changed, saved, "headless"));
        }
    }

    /// <summary>terrain.field-rows の編集部(headless / エディタ共通 = TerrainFieldRowOps の例外変換)。</summary>
    internal static class TerrainFieldRowsEdit
    {
        public static List<string> Apply(TerrainAsset asset, TerrainFieldRowsRequest request)
        {
            try
            {
                return TerrainFieldRowOps.Apply(asset, TerrainAttributes.Current, new TerrainFieldRowOps.Edit(
                    request.Attribute, request.AddPaint, request.AddReference, request.Set, request.Visible, request.Locked, request.Rename,
                    request.InMin, request.InMax, request.OutMin, request.OutMax, request.Remove, request.MoveUp, request.MoveDown));
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Run terrain.field-rows <asset> without options to list the rows and ids." };
            }
        }

        public static IReadOnlyList<TerrainFieldRowDto> List(TerrainAsset asset, string? attribute)
        {
            try
            {
                var list = new List<TerrainFieldRowDto>();
                foreach (TerrainFieldRowOps.RowDto r in TerrainFieldRowOps.List(asset, TerrainAttributes.Current, attribute))
                {
                    list.Add(new TerrainFieldRowDto(r.Id, r.Field, r.Kind, r.Name, r.Visible, r.Locked, r.Source, r.InMin, r.InMax, r.OutMin, r.OutMax, r.Order));
                }
                return list;
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments);
            }
        }
    }

    /// <summary>terrain.layers の編集部(headless / エディタ共通 = TerrainOps.EditLayers の例外変換)。</summary>
    internal static class TerrainLayersEdit
    {
        public static List<string> Apply(TerrainAsset asset, TerrainLayersRequest request)
        {
            try
            {
                return TerrainOps.EditLayers(asset, request.AddPaint, request.Set, request.Visible, request.Locked, request.Alpha, request.Unit,
                    request.WeightAlpha, request.Rename, request.Remove);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Run terrain.layers <asset> without options to list layer names and ids." };
            }
        }
    }

    internal sealed class TerrainSampleHandler(IContentMount mount, AssetSerializer serializer) : IOperationHandler<TerrainSampleRequest, TerrainSampleResponse>
    {
        public Task<TerrainSampleResponse> HandleAsync(TerrainSampleRequest request, OperationContext context)
        {
            (TerrainAsset asset, string real, AssetFileHeader header) = TerrainOpsFiles.Read(mount, serializer, request.AssetPath);
            List<(float X, float Z)> points;
            try
            {
                points = TerrainOps.ParsePoints(request.Points);
            }
            catch (ArgumentException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Points look like \"120.5,64;200,80\"." };
            }
            float tx = 0, ty = 0, tz = 0;
            if (!string.IsNullOrWhiteSpace(request.Translation))
            {
                string[] parts = request.Translation.Split(',', StringSplitOptions.TrimEntries);
                if (parts.Length != 3 || !float.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out tx)
                    || !float.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out ty)
                    || !float.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out tz))
                {
                    throw new OperationException("--translation expects 'x,y,z'", OperationExitCode.InvalidArguments);
                }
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
