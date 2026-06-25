using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    public sealed class AssetManager : IAssetManager
    {
        private readonly Dictionary<AssetId, IAsset> _assets = new();
        private readonly AssetSerializer _serializer;
        private readonly IAssetRegistry _registry; // id → 仮想パス解決(load-by-id)に使う
        private readonly IContentMount _mount;      // 仮想パス → 実ファイルパス

        public AssetManager(IAssetTypeRegistry types, IAssetRegistry registry, IContentMount mount)
        {
            _serializer = new AssetSerializer(types);
            _registry = registry;
            _mount = mount;
        }

        /// <summary>.znasset(実パス)からアセットを復元する(プロパティ + 遅延 bulk)。UI スレッド同期。</summary>
        public IAsset? Load(string realPath) => _serializer.Read(realPath);

        /// <summary>
        /// 型付き id からアセットを非同期ロードして実行時ハンドルを返す。重い World 等を背景スレッドへ
        /// 逃がす。既にロード済みなら再読込せずキャッシュ済みハンドルを返す(冪等)。id が解決できない/
        /// ディスク上の型が <typeparamref name="T"/> でない場合は無効ハンドル(<c>default</c>)を返す。
        /// </summary>
        public async System.Threading.Tasks.Task<AssetHandle<T>> LoadAssetAsync<T>(
            AssetId<T> id, System.Threading.CancellationToken cancellationToken = default) where T : IAsset
        {
            // 1. キャッシュ再利用(冪等)。同 id がロード済みなら handle だけ返す。
            if (_assets.TryGetValue(id.Value, out IAsset? cached) && cached is T)
            {
                return new AssetHandle<T>(id.Value);
            }

            // 2. id → 索引 → 仮想パス → 実パス。いずれか失敗で無効ハンドル。
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return default;
            }

            // 3. 背景でデシリアライズ(重い World)。Read は共有可変状態なしでスレッドセーフ。
            IAsset? loaded = await System.Threading.Tasks.Task.Run(() => _serializer.Read(realPath), cancellationToken);

            // 4. await 後(= 呼び出し元の UI 文脈)で型チェック + キャッシュ登録。型不一致は無効ハンドル。
            if (loaded is not T typed)
            {
                return default;
            }
            return Register(id.Value, typed);
        }

        /// <summary>アセット → .znasset バイト列。</summary>
        public byte[] Serialize(IAsset asset, AssetId id, string? editorMetadata) =>
            _serializer.Write(asset, id, editorMetadata);

        public AssetHandle<T> Register<T>(AssetId id, T asset) where T : IAsset
        {
            if (!id.IsValid)
            {
                throw new ArgumentException("AssetId must be valid.", nameof(id));
            }

            _assets[id] = asset;
            return new AssetHandle<T>(id);
        }

        public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : IAsset
        {
            if (TryGetUntyped(handle.Untyped, out IAsset untyped) && untyped is T typed)
            {
                asset = typed;
                return true;
            }

            asset = default!;
            return false;
        }

        public T Get<T>(AssetHandle<T> handle) where T : IAsset
        {
            if (TryGet(handle, out T asset))
            {
                return asset;
            }

            throw new KeyNotFoundException($"Asset is not loaded or has a different type: {handle.Id}");
        }

        public bool TryGetUntyped(AssetHandle handle, out IAsset asset) =>
            _assets.TryGetValue(handle.Id, out asset!);
    }
}
