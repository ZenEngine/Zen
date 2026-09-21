using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エンティティへのコンポーネント追加の共通ロジック(詳細パネルの Add Component の実体。
    /// レベル / Prefab エディタの両方が同じ経路を通る)。
    /// <list type="bullet">
    /// <item>同じ Entity に同じ型のコンポーネントを**複数持てる**(個体はコンポーネント id で識別する)。
    /// 例外は ZNCLASS(DisallowMultiple) を名乗る型(例: TransformComponent)だけ: その型とその派生は 1 個まで
    /// (追加しない / 候補一覧からも非表示にする)。</item>
    /// <item>schema の requires(C++ ZNCLASS(RequireComponent))を文書側でも解決し、不足分を先に追加する。
    /// 既存コンポーネント(多相一致)で満たされているものは追加しない。</item>
    /// <item>追加は <see cref="EntityDocument.ApplyLocalChange"/> 経由 = id 採番・索引・Undo・dirty・
    /// SceneSync が一括で乗る。</item>
    /// </list>
    /// </summary>
    public static class EntityComponentAdder
    {
        /// <summary>同じ型(実型の完全一致)のコンポーネントが既に付いているか。</summary>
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
        /// <paramref name="typeName"/> を足せるか(拒否/候補の非表示判定)。足せないのは、その型の基底チェーンのどこかが
        /// ZNCLASS(DisallowMultiple) を名乗っていて、その型として読めるコンポーネントが既に付いているときだけ。
        /// </summary>
        public static bool CanAdd(Entity entity, EntityFactory factory, string typeName)
        {
            ZnClass? root = DisallowMultipleRoot(factory, typeName);
            if (root == null)
            {
                return true;
            }
            foreach (ComponentInstance existing in entity.Components)
            {
                if (factory.DerivesFrom(existing.Type, root.Name))
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>自分〜基底チェーンで最初に DisallowMultiple を名乗る型(無ければ null = 複数可)。</summary>
        private static ZnClass? DisallowMultipleRoot(EntityFactory factory, string typeName)
        {
            ZnClass? current = factory.Registry.FindClass(typeName);
            for (int depth = 0; current != null && depth < 64; depth++)
            {
                if (current.DisallowMultiple)
                {
                    return current;
                }
                current = current.BaseId is { } baseId ? factory.Registry.FindClass(baseId) : null;
            }
            return null;
        }

        /// <summary>
        /// 指定型のコンポーネントを requires 解決込みで追加する。
        /// 追加したコンポーネント(型不明・DisallowMultiple の衝突なら null)を返す。
        /// </summary>
        public static ComponentInstance? Add(
            EntityDocument document, Entity entity, EntityFactory factory, string typeName)
        {
            if (!CanAdd(entity, factory, typeName) ||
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
