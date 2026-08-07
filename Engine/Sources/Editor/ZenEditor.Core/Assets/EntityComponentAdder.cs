using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エンティティへのコンポーネント追加の共通ロジック(詳細パネルの Add Component の実体。
    /// レベル / Prefab エディタの両方が同じ経路を通る)。
    /// <list type="bullet">
    /// <item>1 エンティティ 1 型: 同じ型が既に付いていれば追加しない(候補一覧からも非表示にする)。</item>
    /// <item>schema の requires(C++ ZNCLASS(RequireComponent))を文書側でも解決し、不足分を先に追加する。
    /// 既存コンポーネント(多相一致)で満たされているものは追加しない。</item>
    /// <item>追加は <see cref="EntityDocument.ApplyLocalChange"/> 経由 = id 採番・索引・Undo・dirty・
    /// SceneSync が一括で乗る。</item>
    /// </list>
    /// </summary>
    public static class EntityComponentAdder
    {
        /// <summary>同じ型のコンポーネントが既に付いているか(1 エンティティ 1 型の拒否/候補の非表示判定)。</summary>
        public static bool HasComponentOfType(Entity entity, string typeName)
        {
            foreach (ComponentInstance existing in entity.Components)
            {
                if (existing.Type.Name == typeName)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>
        /// 指定型のコンポーネントを requires 解決込みで追加する。
        /// 追加したコンポーネント(型不明・同型重複なら null)を返す。
        /// </summary>
        public static ComponentInstance? Add(
            EntityDocument document, Entity entity, EntityFactory factory, string typeName)
        {
            if (HasComponentOfType(entity, typeName) ||
                factory.CreateComponent(typeName) is not { } component)
            {
                return null;
            }

            foreach (ZnClass required in factory.RequiredComponentClasses(component.Type))
            {
                bool satisfied = factory.DerivesFrom(component.Type, required.Name);
                foreach (ComponentInstance existing in entity.Components)
                {
                    satisfied |= factory.DerivesFrom(existing.Type, required.Name);
                }
                if (satisfied || factory.CreateComponent(required.Name) is not { } dependency)
                {
                    continue;
                }
                dependency.Id = document.AllocateComponentId();
                document.ApplyLocalChange(new AddComponentChange(entity.Id, dependency));
            }

            component.Id = document.AllocateComponentId();
            document.ApplyLocalChange(new AddComponentChange(entity.Id, component));
            return component;
        }
    }
}
