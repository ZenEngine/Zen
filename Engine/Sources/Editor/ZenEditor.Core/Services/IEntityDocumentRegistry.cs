using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// 開いている <see cref="EntityDocument"/>(レベル・Prefab)をアセット id で引く台帳(Docs/Design/Operations.md §6f.3)。
    /// レベルは <see cref="ISceneService"/> が開く・閉じる・切り替える・初回保存で id が決まったときに登録し直し、Prefab エディタは
    /// 文書を作ったときに登録してタブを閉じたときに外す。外からの操作(op)はここで引いた文書へ当てるので、GUI と同じ Undo・dirty・表示の追従に乗る。
    /// 寿命は <see cref="IAssetSessionRegistry"/> と同じ(プロセスが落ちれば消える)。
    /// </summary>
    public interface IEntityDocumentRegistry
    {
        /// <summary>id の開いている文書(無ければ null)。無効 id は常に null。</summary>
        EntityDocument? Find(AssetId id);

        /// <summary>文書が登録された(タブが開いた・レベルを開いた)。引数はその id。<see cref="Register"/> の中で同期して届く。</summary>
        event Action<AssetId>? Registered;

        /// <summary>文書を登録する(同 id は置き換え。無効 id = 未保存の新規は無視)。</summary>
        void Register(EntityDocument document);

        /// <summary>文書を外す(この文書が登録されているときだけ。同 id の別の文書が後から登録されていれば触らない)。</summary>
        void Unregister(EntityDocument document);
    }

    internal sealed class EntityDocumentRegistry : IEntityDocumentRegistry
    {
        private readonly Dictionary<AssetId, EntityDocument> _byId = new();

        public event Action<AssetId>? Registered;

        public EntityDocument? Find(AssetId id) => id.IsValid && _byId.TryGetValue(id, out EntityDocument? document) ? document : null;

        public void Register(EntityDocument document)
        {
            if (document.AssetId.IsValid)
            {
                _byId[document.AssetId] = document;
                Registered?.Invoke(document.AssetId);
            }
        }

        public void Unregister(EntityDocument document)
        {
            if (document.AssetId.IsValid && _byId.TryGetValue(document.AssetId, out EntityDocument? registered) && ReferenceEquals(registered, document))
            {
                _byId.Remove(document.AssetId);
            }
        }
    }
}
