using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Primitives;

namespace ZenEditor.App.Details
{
    /// <summary>
    /// メッシュアセットのマテリアル slot 1 個。<see cref="DefaultMaterial"/> はメッシュ側の割当
    /// (コンポーネントが上書きしなかったときに実際に描かれるマテリアル)。
    /// </summary>
    internal readonly record struct MeshMaterialSlot(string ImportedName, AssetId DefaultMaterial);

    /// <summary>
    /// メッシュ(Static/Skinned)の slot 構成を<b>同期で</b>引けるようにする小さなキャッシュ。
    ///
    /// <para>詳細パネルの customization は毎リビルド走り、そこで I/O をしてはいけない
    /// (<see cref="DetailPanel.Customization.IDetailCustomization"/> の契約)。一方 slot 名は
    /// .znasset の中にしかない。そこでこのキャッシュが「今すぐ答えられる分だけ返す」役を持ち、
    /// 未ロードなら背景ロードを 1 回だけ起こして、届いたら <see cref="Changed"/> で作り直しを促す。</para>
    ///
    /// <para>メッシュを保存すると slot 構成が変わりうるので、保存通知でその id のキャッシュを捨てる。</para>
    /// </summary>
    internal sealed class MeshMaterialSlotCache
    {
        private static readonly IReadOnlyList<MeshMaterialSlot> None = Array.Empty<MeshMaterialSlot>();

        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry _types;
        private readonly ILogService? _log;

        // 以下はすべて UI スレッド限り(TryGet の呼び出し元 = パネルのリビルド。背景ロードの
        // 完了も Dispatcher 経由で UI スレッドへ戻してから触る)。
        private readonly Dictionary<AssetId, IReadOnlyList<MeshMaterialSlot>> _slots = new();
        private readonly HashSet<AssetId> _loading = new();

        public MeshMaterialSlotCache(
            IAssetManager assets, IAssetRegistry registry, IAssetTypeRegistry types, ILogService? log)
        {
            _assets = assets;
            _registry = registry;
            _types = types;
            _log = log;
            // メッシュの再 import/保存で slot が増減する。アプリ寿命の singleton なので購読は解除しない。
            _assets.Saved += OnAssetSaved;
        }

        /// <summary>この id の slot 構成が分かった/変わった。詳細パネルの作り直し契機。</summary>
        public event Action<AssetId>? Changed;

        /// <summary>
        /// slot 構成を返す。<b>null = まだ分からない</b>(背景ロードを起こした。後で <see cref="Changed"/>)。
        /// 空リスト = メッシュではない / slot を持たない(呼び出し側は汎用表示へ退避する)。
        /// </summary>
        public IReadOnlyList<MeshMaterialSlot>? TryGet(AssetId mesh)
        {
            if (!mesh.IsValid)
            {
                return None;
            }
            if (_slots.TryGetValue(mesh, out IReadOnlyList<MeshMaterialSlot>? cached))
            {
                return cached;
            }
            // 既にロード済み(メッシュエディタを開いた等)なら待たずに読める。
            if (_assets.TryGetUntyped(new AssetHandle(mesh), out Asset loaded) && Extract(loaded) is { } ready)
            {
                _slots[mesh] = ready;
                return ready;
            }
            BeginLoad(mesh);
            return null;
        }

        private void BeginLoad(AssetId mesh)
        {
            if (!_loading.Add(mesh))
            {
                return; // 同 id の多重ロードを起こさない(リビルドは何度でも走る)
            }
            _ = LoadAsync(mesh);
        }

        private async Task LoadAsync(AssetId mesh)
        {
            IReadOnlyList<MeshMaterialSlot> slots = None;
            try
            {
                slots = await LoadSlotsAsync(mesh).ConfigureAwait(false) ?? None;
            }
            catch (Exception error)
            {
                // slot 名が出ないだけで編集は続けられる(汎用の配列行へ退避する)。黙らせはしない。
                _log?.Log(LogLevel.Warning, $"メッシュの slot 構成を読めませんでした: {mesh} — {error}", "DetailPanel");
            }
            Dispatcher.UIThread.Post(() =>
            {
                _loading.Remove(mesh);
                _slots[mesh] = slots;
                Changed?.Invoke(mesh);
            });
        }

        private async Task<IReadOnlyList<MeshMaterialSlot>?> LoadSlotsAsync(AssetId mesh)
        {
            // ディスク上の型で分岐する(LoadAssetAsync は型付き。型違いは無効ハンドルになる)。
            if (!_registry.TryGetAsset(mesh, out AssetRecord record)
                || !_types.TryGetTypeByWireId(record.TypeId, out Type? assetType))
            {
                return None;
            }
            if (assetType == typeof(StaticMeshAsset))
            {
                AssetHandle<StaticMeshAsset> handle =
                    await _assets.LoadAssetAsync<StaticMeshAsset>(mesh).ConfigureAwait(false);
                return _assets.TryGet(handle, out StaticMeshAsset asset) ? Map(asset.Materials) : None;
            }
            if (assetType == typeof(SkinnedMeshAsset))
            {
                AssetHandle<SkinnedMeshAsset> handle =
                    await _assets.LoadAssetAsync<SkinnedMeshAsset>(mesh).ConfigureAwait(false);
                return _assets.TryGet(handle, out SkinnedMeshAsset asset) ? Map(asset.Materials) : None;
            }
            return None;
        }

        private void OnAssetSaved(AssetId id)
        {
            void Invalidate()
            {
                if (_slots.Remove(id))
                {
                    Changed?.Invoke(id);
                }
            }
            if (Dispatcher.UIThread.CheckAccess())
            {
                Invalidate();
            }
            else
            {
                Dispatcher.UIThread.Post(Invalidate);
            }
        }

        /// <summary>メッシュアセットなら slot 構成を、そうでなければ null(= 判定不能)。</summary>
        private static IReadOnlyList<MeshMaterialSlot>? Extract(Asset asset) => asset switch
        {
            StaticMeshAsset staticMesh => Map(staticMesh.Materials),
            SkinnedMeshAsset skinnedMesh => Map(skinnedMesh.Materials),
            _ => null,
        };

        private static IReadOnlyList<MeshMaterialSlot> Map(List<StaticMaterialSlot> slots)
        {
            var mapped = new MeshMaterialSlot[slots.Count];
            for (int i = 0; i < slots.Count; i++)
            {
                mapped[i] = new MeshMaterialSlot(slots[i].ImportedName, slots[i].Material.Value);
            }
            return mapped;
        }
    }
}
