using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// マテリアルインスタンス(.materialinstance)を cook する。
    ///
    /// <para>
    /// 親チェーン(instance-of-instance 可)を根の <see cref="MaterialAsset"/> まで遡上し
    /// (<see cref="MaterialInstanceChain"/>)、根のグラフを根と同じ工程で焼き(<see cref="MaterialBake"/>)、
    /// チェーンの override を leaf-wins でマージしてパラメータブロックへ上書きしてから、
    /// **根と同じ 'MATL' product** として書き出す。<c>sourceHash</c> は根と同一なので PSO は
    /// 系統全体で共有される(ランタイムは親子を区別しない)。
    /// </para>
    /// <para>
    /// override の突き合わせは <b>parameterId(Guid)のみ</b>。表示名は照合に使わないので、親側で
    /// パラメータをリネームしても override は繋がったままで、名前修復のパスは存在しない。
    /// 親に存在しない Guid の override は「孤立」として警告し、無視する(黙って別パラメータへ
    /// 吸い込ませない — 名前キー方式で起きる誤爆をここで構造的に排除している)。
    /// </para>
    /// </summary>
    public sealed class MaterialInstanceCooker : AssetCooker<MaterialInstanceAsset>
    {
        // インスタンス cook の変換閉包は親と同一(同じアセンブリ群・同じ焼き工程・同じ外部ツール)なので、
        // 親の Tool Manifest ハッシュをそのまま使う。独自の版号は持たない(完全統一 = 手動版号廃止)。
        public override string CacheStamp => MaterialCooker.SharedCacheStamp;

        private readonly IAssetTypeRegistry _types;

        public MaterialInstanceCooker(IAssetTypeRegistry types) : base(types) => _types = types;

        public override AssetCookResult Cook(MaterialInstanceAsset asset, AssetCookContext context)
        {
            // 自身の header を先に読む(selfId = チェーンの自己参照/循環検出の起点)。
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            // 親チェーンを根まで遡上する。**全祖先を OpenDependencySource で開く** =
            // チェーン中のどのアセットを編集してもこの cook が無効化される(Include 依存の自動記録)。
            var serializer = new AssetSerializer(_types);
            if (!MaterialInstanceChain.TryResolve(
                    asset, src.AssetId,
                    id => context.OpenDependencySource(id) is { } path ? serializer.Read(path) : null,
                    out MaterialAsset? parent,
                    out IReadOnlyList<MaterialInstanceAsset> chain,
                    out string? chainError)
                || parent == null)
            {
                return AssetCookResult.Fail(chainError ?? "親マテリアルのチェーンを解決できません。");
            }

            // 根のグラフを根と同じ工程で焼く(生成ソース/DXIL/レイアウトは根と完全に一致する)。
            if (!MaterialBake.TryBake(parent.ToGraph(), out MaterialBakeResult? baked, out IReadOnlyList<string> errors)
                || baked == null)
            {
                return AssetCookResult.Fail(errors.ToArray());
            }
            MaterialBakeResult bake = baked;

            // チェーンの override を leaf-wins でマージしてから適用(根→leaf の順次適用と等価)。
            MaterialInstanceChain.MergedOverrides merged = MaterialInstanceChain.MergeOverrides(chain);
            var warnings = new List<string>();
            byte[] paramBlock = ApplyValueOverrides(merged, bake, warnings);
            List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures =
                ApplyTextureOverrides(merged, bake, warnings);

            MaterialBake.Write(
                context.OutputPath,
                src.AssetId,
                // **産物の型 ID は親と同じ 'MATL'**(ソースの 'MATI' ではない)。ランタイムの
                // ResourceManager はこの ID で ResMaterial を立てる = インスタンス専用の Res 型が要らない。
                MaterialAssetTypeId,
                bake!,
                paramBlock,
                textures,
                textures.Select(t => new AssetId(t.Texture.Low, t.Texture.High)));

            warnings.AddRange(bake.Compiled.Diagnostics
                .Where(d => d.Severity == Compiler.DiagnosticSeverity.Warning)
                .Select(d => d.Message));
            warnings.AddRange(bake.Warnings);
            return AssetCookResult.Ok(warnings.ToArray());
        }

        /// <summary>親と同じ "Zen.Material"(C++ ResMaterial::kTypeId)。</summary>
        private static readonly AssetTypeId MaterialAssetTypeId = AssetTypeId.Hash("Zen.Material");

        /// <summary>
        /// 親のブロックを複製し、Guid 一致した override 値だけを offsetInBlock へ書き込む。
        ///
        /// <para>
        /// kind は厳格に照合する: スカラ override は componentCount==1 のパラメータへ、ベクタ override は
        /// componentCount>=2 へだけ効く。不一致は警告してスキップ — パラメータが別種で作り直され
        /// Guid が再利用された場合に、スカラ値がベクタの X 成分を黙って潰す(あるいはその逆)のを防ぐ。
        /// </para>
        /// </summary>
        private static byte[] ApplyValueOverrides(
            MaterialInstanceChain.MergedOverrides merged, MaterialBakeResult bake, List<string> warnings)
        {
            byte[] block = (byte[])bake.ParamBlock.Clone();
            Dictionary<Guid, ZenEditor.Generated.Cpp.MaterialProductParameterData> byId =
                bake.Parameters.ToDictionary(p => ToGuid(p.ParameterId));

            foreach (MaterialScalarOverride over in merged.Scalars.Values)
            {
                if (!byId.TryGetValue(over.ParameterId, out ZenEditor.Generated.Cpp.MaterialProductParameterData? entry))
                {
                    warnings.Add(Orphan("スカラ", over.ParameterId, over.ParameterName));
                    continue;
                }
                if (entry.ComponentCount != 1)
                {
                    warnings.Add(KindMismatch("スカラ", over.ParameterId, over.ParameterName, entry.ComponentCount));
                    continue;
                }
                BinaryPrimitives.WriteSingleLittleEndian(
                    block.AsSpan((int)entry.OffsetInBlock, sizeof(float)), over.Value);
            }

            foreach (MaterialVectorOverride over in merged.Vectors.Values)
            {
                if (!byId.TryGetValue(over.ParameterId, out ZenEditor.Generated.Cpp.MaterialProductParameterData? entry))
                {
                    warnings.Add(Orphan("ベクタ", over.ParameterId, over.ParameterName));
                    continue;
                }
                if (entry.ComponentCount < 2)
                {
                    warnings.Add(KindMismatch("ベクタ", over.ParameterId, over.ParameterName, entry.ComponentCount));
                    continue;
                }
                ReadOnlySpan<float> components = [over.Value.R, over.Value.G, over.Value.B, over.Value.A];
                for (int i = 0; i < entry.ComponentCount; i++)
                {
                    BinaryPrimitives.WriteSingleLittleEndian(
                        block.AsSpan((int)(entry.OffsetInBlock + i * sizeof(float)), sizeof(float)), components[i]);
                }
            }
            return block;
        }

        /// <summary>テクスチャ参照表を複製し、Guid 一致した行の参照先だけ差し替える。</summary>
        private static List<ZenEditor.Generated.Cpp.MaterialProductTextureData> ApplyTextureOverrides(
            MaterialInstanceChain.MergedOverrides merged, MaterialBakeResult bake, List<string> warnings)
        {
            List<ZenEditor.Generated.Cpp.MaterialProductTextureData> textures = bake.Textures
                .Select(t => new ZenEditor.Generated.Cpp.MaterialProductTextureData
                {
                    OffsetInBlock = t.OffsetInBlock,
                    Texture = t.Texture,
                    ParameterId = t.ParameterId,
                    Name = t.Name,
                    // サンプラ override は親の値をそのまま引き継ぐ(インスタンスは参照 Guid の差し替えのみ)。
                    AddressOverride = t.AddressOverride,
                    AddressOverrideV = t.AddressOverrideV,
                    FilterOverride = t.FilterOverride,
                    Kind = t.Kind, // 欄の役割も親のまま(インスタンスは参照 Guid の差し替えのみ)
                })
                .ToList();

            foreach (MaterialTextureOverride over in merged.Textures.Values)
            {
                int index = textures.FindIndex(t => ToGuid(t.ParameterId) == over.ParameterId);
                if (index < 0)
                {
                    warnings.Add(Orphan("テクスチャ", over.ParameterId, over.ParameterName));
                    continue;
                }
                textures[index].Texture = (AssetId)over.Texture;
            }
            return textures;
        }

        // 親に無い Guid = パラメータが削除された(あるいは作り直された)。名前で拾い直すと別物へ
        // 誤って繋がるので、繋がずに可視化する(エディタ側で「孤立した override」として扱う)。
        private static string Orphan(string kind, Guid id, string name) =>
            $"{kind} override '{name}'({id:D})に対応するパラメータが親マテリアルにありません(無視しました)。";

        // Guid は一致するが種別が違う = パラメータが別種で作り直された(Guid 再利用)。黙って部分適用しない。
        private static string KindMismatch(string kind, Guid id, string name, uint componentCount) =>
            $"{kind} override '{name}'({id:D})の対象パラメータは成分数 {componentCount} で、種別が一致しません(無視しました)。";

        private static Guid ToGuid(AssetId id)
        {
            Span<byte> bytes = stackalloc byte[16];
            BinaryPrimitives.WriteUInt64LittleEndian(bytes[..8], id.Low);
            BinaryPrimitives.WriteUInt64LittleEndian(bytes[8..], id.High);
            return new Guid(bytes);
        }
    }
}
