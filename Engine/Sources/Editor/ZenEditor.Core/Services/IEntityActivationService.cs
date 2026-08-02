using System;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// アウトライナー行の「アクティベート」(ダブルクリック)を配る seam。
    /// Outliner は entity を publish するだけで、その意味(Prefab インスタンスならエディタを開く等)は
    /// 知らない。消費側(PrefabEditor 等の contribution)が購読して自分の型を判定する
    /// (<see cref="ISelectionService"/> と同じ「Outliner は publish・意味は購読側」の分業)。
    /// </summary>
    public interface IEntityActivationService
    {
        /// <summary>エンティティ行がアクティベートされた(ダブルクリック)。</summary>
        event Action<Entity>? Activated;

        /// <summary>アクティベートを通知する(Outliner が呼ぶ)。</summary>
        void Publish(Entity entity);
    }

    public sealed class EntityActivationService : IEntityActivationService
    {
        public event Action<Entity>? Activated;

        public void Publish(Entity entity) => Activated?.Invoke(entity);
    }
}
