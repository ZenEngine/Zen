using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Effect.Modules;

namespace ZenEditor.Effect.Editing
{
    /// <summary>
    /// 開いている Effect ドキュメントの置き場(AssetId ごとに 1 つ。UI 非依存)。エディタのタブ(VM)はここから受け取った
    /// ドキュメントを表示・編集するだけで、ドキュメントを自分では作らない。外からの編集(Operations の <c>effect.edit</c>・
    /// 将来のスクリプト)もここで引いたドキュメントへ適用する = 変更は Document のイベントで VM に届く(Undo・dirty・
    /// プレビューは VM 側の既存の経路)。View(タブ窓)から VM やドキュメントを探す必要が無い。
    /// </summary>
    public interface IEffectDocumentRegistry
    {
        /// <summary>開く(既に開いていればそれを返す)。<paramref name="library"/> は新しく開くときだけ使う。</summary>
        EffectDocument Open(AssetId assetId, EffectAsset asset, EffectModuleLibrary library);

        bool TryGet(AssetId assetId, out EffectDocument document);

        /// <summary>閉じる(タブを閉じたとき)。開いていなければ何もしない。</summary>
        void Close(AssetId assetId);

        IReadOnlyList<AssetId> OpenAssets { get; }
    }

    public sealed class EffectDocumentRegistry : IEffectDocumentRegistry
    {
        private readonly Dictionary<AssetId, EffectDocument> _documents = new();
        private readonly object _lock = new();
        private readonly Compile.EffectReferenceResolver? _references;

        /// <param name="references">参照先 Effect の引き方(開いたドキュメントの検査・プレビューが使う。null = 参照はエラー)。</param>
        public EffectDocumentRegistry(Compile.EffectReferenceResolver? references = null) => _references = references;

        public EffectDocument Open(AssetId assetId, EffectAsset asset, EffectModuleLibrary library)
        {
            lock (_lock)
            {
                if (_documents.TryGetValue(assetId, out EffectDocument? existing) && ReferenceEquals(existing.Asset, asset))
                {
                    return existing;
                }
                var document = new EffectDocument(asset, library) { AssetId = assetId, ReferenceResolver = _references };
                _documents[assetId] = document;
                return document;
            }
        }

        public bool TryGet(AssetId assetId, out EffectDocument document)
        {
            lock (_lock)
            {
                return _documents.TryGetValue(assetId, out document!);
            }
        }

        public void Close(AssetId assetId)
        {
            lock (_lock)
            {
                _documents.Remove(assetId);
            }
        }

        public IReadOnlyList<AssetId> OpenAssets
        {
            get
            {
                lock (_lock)
                {
                    return _documents.Keys.ToList();
                }
            }
        }
    }
}
