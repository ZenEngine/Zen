using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Placement.Ledger;
using ZenEditor.Placement.Recipe;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>placement.override</c> の headless 実装(Docs/Design/ProceduralLandscape.md §6.5 台帳)。
    /// レベルを読む → 拡張ブロブ(Kind "placementoverrides"、JSON)を <see cref="PlacementOverridesLevelExtension.Decode"/> で開く →
    /// 項目を追加/更新/削除 → 同じ AssetId・エディタメタデータでレベルを書き戻す(AssetManager 不使用 = TerrainImportHeightmapHandler と同形)。
    /// 個体の特定は焼き結果 product('PLCD')を <see cref="PlacementProductReader"/> で読み、候補 ID か最近傍で引く。
    /// 台帳は「次の bake-placement」が事前登録として読む(§6.3 手順 1)。product 自体はここでは触らない。
    /// </summary>
    internal sealed class PlacementOverrideHandler(IContentMount mount, AssetSerializer serializer)
        : IOperationHandler<PlacementOverrideRequest, PlacementOverrideResponse>
    {
        public Task<PlacementOverrideResponse> HandleAsync(PlacementOverrideRequest request, OperationContext context)
        {
            if (!mount.TryResolve(request.LevelPath, out string levelReal) || string.IsNullOrEmpty(levelReal) || !File.Exists(levelReal)
                || !AssetFile.TryReadHeader(levelReal, out AssetFileHeader levelHeader))
            {
                throw new OperationException($"Level asset not found: {request.LevelPath}");
            }
            if (serializer.Read(levelReal) is not EntityAsset level)
            {
                throw new OperationException($"Not a level asset: {request.LevelPath}");
            }
            DocumentExtensionRecord? record = level.Extensions.FirstOrDefault(e => e.Kind == PlacementOverridesLevelExtension.ExtensionKind);
            PlacementOverridesLedger ledger = PlacementOverridesLevelExtension.Decode(record?.Data) ?? new PlacementOverridesLedger();

            if (request.List)
            {
                return Task.FromResult(Respond(request.LevelPath, "list", ledger, null));
            }

            if (!string.IsNullOrWhiteSpace(request.Clear))
            {
                int before = ledger.Entries.Count;
                if (string.Equals(request.Clear, "all", StringComparison.OrdinalIgnoreCase))
                {
                    ledger.Entries.Clear();
                }
                else
                {
                    ulong id = ParseCandidateId(request.Clear);
                    ledger.Entries.RemoveAll(e => e.CandidateIdValue == id);
                }
                if (ledger.Entries.Count == before)
                {
                    throw new OperationException($"No ledger entry with candidate id {request.Clear}.", OperationExitCode.InvalidArguments);
                }
                WriteBack(level, ledger, record, levelReal, levelHeader);
                context.Info($"removed {before - ledger.Entries.Count} entries");
                return Task.FromResult(Respond(request.LevelPath, "clear", ledger, null));
            }

            PlacementOverrideOp op = ParseOp(request.Op);
            PlacementProductData product = ReadProduct(request);
            PlacementProductInstance instance = FindInstance(request, product, context);

            // Move/Pin は実体を丸ごと持つ(元候補が消えても復元可)。位置は地形原点基準 m(product の origin を引く)。
            var entry = new PlacementOverrideEntry
            {
                CandidateIdValue = instance.CandidateId,
                Op = op,
                LayerIndex = instance.LayerIndex,
                SpeciesIndex = instance.SpeciesIndex,
                SectorX = instance.SectorX,
                SectorZ = instance.SectorZ,
                X = instance.X,
                Y = instance.Y,
                Z = instance.Z,
                Scale = instance.Scale,
                Rotation = instance.Rotation,
                Seed = instance.Seed,
            };
            if (op != PlacementOverrideOp.Delete)
            {
                if (!string.IsNullOrWhiteSpace(request.To))
                {
                    (float wx, float wy, float wz) = ParseVector3(request.To, "--to");
                    entry.X = wx - product.OriginX;
                    entry.Y = wy - product.OriginY;
                    entry.Z = wz - product.OriginZ;
                    entry.SectorX = (int)MathF.Floor(entry.X / product.SectorSize);
                    entry.SectorZ = (int)MathF.Floor(entry.Z / product.SectorSize);
                }
                if (request.Scale is { } scale)
                {
                    if (scale <= 0.0)
                    {
                        throw new OperationException("--scale must be > 0.", OperationExitCode.InvalidArguments);
                    }
                    entry.Scale = (float)scale;
                }
                if (request.Rotation is { } rotation)
                {
                    entry.Rotation = unchecked((uint)rotation);
                }
                else if (request.Yaw is { } yaw)
                {
                    entry.Rotation = PlacementBakeSideEffects.PackYawDegrees((float)yaw);
                }
            }
            else if (!string.IsNullOrWhiteSpace(request.To) || request.Scale != null || request.Yaw != null || request.Rotation != null)
            {
                context.Warning("--to/--scale/--yaw/--rotation are ignored for --op delete.");
            }

            // 同じ候補 ID の項目は 1 つ(追記ではなく更新)。
            int existing = ledger.Entries.FindIndex(e => e.CandidateIdValue == entry.CandidateIdValue);
            if (existing >= 0)
            {
                ledger.Entries[existing] = entry;
            }
            else
            {
                ledger.Entries.Add(entry);
            }
            WriteBack(level, ledger, record, levelReal, levelHeader);
            return Task.FromResult(Respond(request.LevelPath, existing >= 0 ? "update" : "add", ledger, entry));
        }

        private PlacementProductData ReadProduct(PlacementOverrideRequest request)
        {
            string productVirtual = request.Product ?? DefaultProductPath(request.LevelPath);
            if (!mount.TryResolve(productVirtual, out string productReal) || string.IsNullOrEmpty(productReal) || !File.Exists(productReal))
            {
                throw new OperationException($"Placement product not found: {productVirtual} (bake first with bake-placement, or pass --product).");
            }
            try
            {
                return PlacementProductReader.Read(productReal);
            }
            catch (InvalidDataException e)
            {
                throw new OperationException($"Cannot read placement product {productVirtual}: {e.Message}");
            }
        }

        private static PlacementProductInstance FindInstance(PlacementOverrideRequest request, PlacementProductData product, OperationContext context)
        {
            bool hasId = !string.IsNullOrWhiteSpace(request.Id), hasNear = !string.IsNullOrWhiteSpace(request.Near);
            if (hasId == hasNear)
            {
                throw new OperationException("Pass exactly one of --id <candidateId> or --near <x,y,z>.", OperationExitCode.InvalidArguments);
            }
            if (hasId)
            {
                ulong id = ParseCandidateId(request.Id!);
                return product.FindById(id) ?? throw new OperationException($"No baked instance with candidate id {id}.");
            }
            (float x, float y, float z) = ParseVector3(request.Near!, "--near");
            PlacementProductInstance nearest = product.FindNearest(x, y, z, out float distance)
                ?? throw new OperationException("The placement product contains no instances.");
            context.Info($"nearest instance: id={nearest.CandidateId} at world ({product.OriginX + nearest.X:0.###},{product.OriginY + nearest.Y:0.###},{product.OriginZ + nearest.Z:0.###}) distance={distance:0.###} m");
            return nearest;
        }

        private void WriteBack(EntityAsset level, PlacementOverridesLedger ledger, DocumentExtensionRecord? record, string levelReal, AssetFileHeader header)
        {
            if (ledger.Entries.Count == 0)
            {
                if (record != null)
                {
                    level.Extensions.Remove(record); // 空の台帳は書かない(拡張を持たないレベルと同じ形 = Capture と同じ規則)
                }
            }
            else if (record != null)
            {
                record.Data = PlacementOverridesLevelExtension.Encode(ledger);
            }
            else
            {
                level.Extensions.Add(new DocumentExtensionRecord { Kind = PlacementOverridesLevelExtension.ExtensionKind, Data = PlacementOverridesLevelExtension.Encode(ledger) });
            }
            File.WriteAllBytes(levelReal, serializer.Write(level, header.AssetId, header.EditorMetadata));
        }

        private static PlacementOverrideResponse Respond(string levelPath, string action, PlacementOverridesLedger ledger, PlacementOverrideEntry? entry) =>
            new(levelPath, action, ledger.Entries.Count, entry != null ? ToDto(entry) : null, ledger.Entries.Select(ToDto).ToList());

        private static PlacementOverrideEntryDto ToDto(PlacementOverrideEntry e) =>
            new(e.CandidateId, e.Op.ToString(), e.LayerIndex, e.SpeciesIndex, e.SectorX, e.SectorZ, e.X, e.Y, e.Z, e.Scale, e.Rotation, e.Seed);

        private static PlacementOverrideOp ParseOp(string? op) => op?.Trim().ToLowerInvariant() switch
        {
            "delete" => PlacementOverrideOp.Delete,
            "move" => PlacementOverrideOp.Move,
            "pin" => PlacementOverrideOp.Pin,
            null or "" => throw new OperationException("--op delete|move|pin is required (or --list / --clear).", OperationExitCode.InvalidArguments),
            _ => throw new OperationException($"Unknown --op '{op}' (delete|move|pin).", OperationExitCode.InvalidArguments),
        };

        private static ulong ParseCandidateId(string text)
        {
            string t = text.Trim();
            if (t.StartsWith("0x", StringComparison.OrdinalIgnoreCase) && ulong.TryParse(t[2..], NumberStyles.HexNumber, CultureInfo.InvariantCulture, out ulong hex))
            {
                return hex;
            }
            if (ulong.TryParse(t, NumberStyles.None, CultureInfo.InvariantCulture, out ulong id))
            {
                return id;
            }
            throw new OperationException($"Invalid candidate id '{text}' (decimal u64 or 0x hex).", OperationExitCode.InvalidArguments);
        }

        private static (float X, float Y, float Z) ParseVector3(string text, string option)
        {
            string[] parts = text.Split(',', StringSplitOptions.TrimEntries);
            if (parts.Length != 3
                || !float.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float x)
                || !float.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float y)
                || !float.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out float z))
            {
                throw new OperationException($"{option} expects x,y,z (metres), got '{text}'.", OperationExitCode.InvalidArguments);
            }
            return (x, y, z);
        }

        private static string DefaultProductPath(string levelPath)
        {
            int slash = levelPath.LastIndexOf('/');
            string folder = slash >= 0 ? levelPath[..slash] : string.Empty;
            string name = Path.GetFileNameWithoutExtension(levelPath);
            return $"{folder}/{name}_Placement{AssetFile.Extension}";
        }
    }
}
