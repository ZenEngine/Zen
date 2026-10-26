using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 書くために開いたアセット。<see cref="Level"/>(レベル = 開いている文書へ当てて確定)か <see cref="Edit"/>(他 = 共有実体を書いて確定)の
    /// どちらか 1 つが入る。<see cref="View"/> は読みと同じ形(<see cref="AssetObjects.Resolve"/> に渡す)。
    /// </summary>
    public sealed record AssetEditView(AssetView View, LevelEdit? Level, AssetEdit<Asset>? Edit);

    /// <summary>
    /// アセットを型を問わず書く op(<c>assets.set</c>。Operations.md §6f.4)の入口。zen.exe とエディタで同じ 1 つ:
    /// レベル・Prefab は <see cref="LevelEditing.OpenWorldAsync"/>(開いている文書。操作の途中なら拒否)、他は <see cref="AssetEditing.OpenAsync{T}"/>
    /// (共有実体。ストローク中なら拒否)。開いてから確定までは await しない。メインスレッドで呼ぶ。
    /// </summary>
    public sealed class AssetWriting(IContentMount mount, IAssetRegistry registry, IAssetTypeRegistry types, AssetEditing editing, LevelEditing levels)
    {
        private static readonly AssetOpenOptions Options = new() { Kind = "The" };

        /// <summary>応答の <c>host</c>(zen.exe = headless / エディタ = editor)。</summary>
        public string HostName => editing.HostName;

        /// <summary>無い・型が登録されていない・触れない(操作の途中)場合は <see cref="OperationException"/>。</summary>
        public async Task<AssetEditView> OpenAsync(string virtualPath, CancellationToken cancellation = default)
        {
            (string resolved, AssetFileHeader header, Type clrType) = AssetReading.ResolveType(mount, types, virtualPath);
            if (typeof(EntityAsset).IsAssignableFrom(clrType))
            {
                // レベルも Prefab も World の文書へ当てる(Prefab は開いているタブ、無ければ共有実体から組む)。
                LevelEdit level = await levels.OpenWorldAsync(virtualPath, cancellation).ConfigureAwait(true);
                return new AssetEditView(new AssetView(level.Document.Asset, level.VirtualPath, AssetReading.DisplayName(types, clrType), level.Document, level.SwitchedLevel), level, null);
            }
            AssetEdit<Asset> edit = await editing.OpenAsync<Asset>(virtualPath, Options, cancellation).ConfigureAwait(true);
            string path = AssetReading.IndexedPath(registry, header.AssetId, resolved);
            return new AssetEditView(new AssetView(edit.Asset, path, AssetReading.DisplayName(types, edit.Asset.GetType()), Document: null, SwitchedLevel: false), null, edit);
        }

        /// <summary>値の中の参照の「受ける形」(Operations.md §6f.2)の解決: アセットは仮想パス(拡張子の省略可)、エンティティは <paramref name="document"/>(無ければエンティティの形は解決できない)。</summary>
        public PropertyValuePatch.IReferenceForms References(EntityDocument? document) => new ReferenceForms(mount, document);

        private sealed class ReferenceForms(IContentMount mount, EntityDocument? document) : PropertyValuePatch.IReferenceForms
        {
            public string? ResolveAssetPath(string virtualPath)
            {
                try
                {
                    // op の `<asset>` と同じ解決(拡張子の省略を補い、ヘッダから id を読む)。索引の更新を待たない。
                    return AssetEditPaths.Resolve(mount, virtualPath, typeof(Asset), Options).Header.AssetId.ToString();
                }
                catch (OperationException)
                {
                    return null;
                }
            }

            public string? ResolveEntityId(long id) =>
                id > 0 && document != null && document.Index.TryGetEntity(new EntityId((ulong)id), out _) ? Text((ulong)id) : null;

            public string? ResolveEntityName(string name, out string problem)
            {
                if (document == null)
                {
                    problem = $"'{name}': this asset has no entities to refer to by name";
                    return null;
                }
                Entity[] matches = All(document.Asset.Entities).Where(e => e.Name == name).ToArray();
                problem = matches.Length switch
                {
                    0 => $"no entity named '{name}' in this document",
                    1 => string.Empty,
                    _ => $"'{name}' matches {matches.Length} entities ({string.Join(", ", matches.Select(e => "e" + e.Id.Value))}); use {{\"id\": n}}",
                };
                return matches.Length == 1 ? Text(matches[0].Id.Value) : null;
            }

            // この文書の個体 = スコープ無し(Prefab の派生個体の連鎖は無い)。
            private static string Text(ulong entity) => new SceneObjectRef(instances: null, entity).ToString();

            private static IEnumerable<Entity> All(IEnumerable<Entity> roots)
            {
                foreach (Entity root in roots)
                {
                    yield return root;
                    foreach (Entity child in All(root.Children))
                    {
                        yield return child;
                    }
                }
            }
        }
    }
}
