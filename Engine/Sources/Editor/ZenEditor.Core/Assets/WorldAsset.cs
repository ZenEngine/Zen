using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 1 シーン(レベル/ワールド)を表すアセット。<see cref="Entity"/> のツリーを保持する。
    /// </summary>
    public class WorldAsset : IAsset
    {
        /// <summary>レベルの表示名(アウトライナーのルート行に出す)。</summary>
        public string Name { get; set; } = string.Empty;

        /// <summary>レベル直下のエンティティ。各 <see cref="Entity"/> はさらに子を持てる。</summary>
        public List<Entity> Entities { get; } = new();

        /// <summary>エンティティをツリーから取り除く(見つかれば true)。</summary>
        public bool RemoveEntity(Entity entity)
        {
            if (Entities.Remove(entity))
            {
                return true;
            }
            foreach (Entity root in Entities)
            {
                if (RemoveRecursive(root, entity))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>
        /// entity を newParent(null=ルート)の index 位置へ移動する。検証は呼び出し側の責務。
        /// </summary>
        public void MoveEntity(Entity entity, Entity? newParent, int index)
        {
            RemoveEntity(entity);
            List<Entity> list = newParent?.Children ?? Entities;
            index = Math.Clamp(index, 0, list.Count);
            list.Insert(index, entity);
        }

        private static bool RemoveRecursive(Entity node, Entity entity)
        {
            if (node.Children.Remove(entity))
            {
                return true;
            }
            foreach (Entity child in node.Children)
            {
                if (RemoveRecursive(child, entity))
                {
                    return true;
                }
            }
            return false;
        }
    }
}
