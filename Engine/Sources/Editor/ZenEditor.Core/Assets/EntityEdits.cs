using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エンティティの構造編集(作成・付け替え・コンポーネントの追加/取り除き)の共通入口。GUI(エンティティ作成メニュー・
    /// Prefab エディタ・詳細パネル・アウトライナー)と外からの操作(<c>level.entity.*</c> / <c>level.component.*</c>)が同じこれを通る
    /// (Docs/Design/SceneEditModel.md §5)。削除の入口は <see cref="EntityDocument.DeleteChangesFor"/>(拡張が削除の意味を決める)。
    /// <list type="bullet">
    /// <item>ここは**検証と変更列の組み立て**だけ。適用は呼び手が <see cref="EntityDocument.ApplyLocalChanges"/> で 1 回
    /// = Undo 1 段・dirty・Changed 通知・ランタイム同期が一括で乗る(依存コンポーネントの追加も同じ 1 段)。</item>
    /// <item>同じ Entity に同じ型のコンポーネントを**複数持てる**(個体はコンポーネント id で識別する)。例外は
    /// ZNCLASS(DisallowMultiple) を名乗る型(例: TransformComponent)とその派生だけ: 1 個まで。</item>
    /// <item>schema の requires(C++ ZNCLASS(RequireComponent))を文書側でも解決し、不足分を先に足す
    /// (エディタの真実は文書。ランタイム World の自動追加だけでは文書に残らない)。既存(多相一致)で満たされていれば足さない。</item>
    /// </list>
    /// </summary>
    public static class EntityEdits
    {
        /// <summary>検証の結果(<see cref="Error"/> が null なら成功。<see cref="Changes"/> を 1 回で適用する)。</summary>
        public sealed record Plan(IReadOnlyList<ISceneChange> Changes, string? Error)
        {
            public static Plan Fail(string error) => new(Array.Empty<ISceneChange>(), error);
        }

        /// <summary>作成の計画: 組み立てたエンティティ(id・コンポーネント込み)と、それを挿入する変更。</summary>
        public sealed record CreatePlan(Entity? Entity, IReadOnlyList<ISceneChange> Changes, string? Error);

        /// <summary>コンポーネント追加の計画: 主コンポーネントと、依存を含めて足す変更列(依存 → 主の順)。</summary>
        public sealed record AddComponentPlan(ComponentInstance? Component, IReadOnlyList<ComponentInstance> Dependencies,
            IReadOnlyList<ISceneChange> Changes, string? Error);

        // ===== 作成 =====

        /// <summary>
        /// 新しいエンティティを組み立てて <paramref name="parent"/>(None = ルート)の <paramref name="index"/>(null = 末尾)へ挿入する計画。
        /// <paramref name="componentTypes"/> が空なら既定のコンポーネント(Transform)1 個。並びの順に足し、各々の requires を先に解決する。
        /// 主役(<see cref="Entity.ActiveComponent"/>)と表示の型ラベルは最初に指定した型。
        /// </summary>
        public static CreatePlan PlanCreate(EntityDocument document, EntityFactory factory, string name,
            IReadOnlyList<string> componentTypes, EntityId parent, int? index = null)
        {
            if (parent.IsValid && !document.Index.TryGetEntity(parent, out _))
            {
                return new CreatePlan(null, Array.Empty<ISceneChange>(), $"parent entity {parent.Value} not found");
            }
            int count = ChildCount(document, parent);
            if (index is { } requested && (requested < 0 || requested > count))
            {
                return new CreatePlan(null, Array.Empty<ISceneChange>(), $"index {requested} is out of range (0..{count})");
            }
            var entity = new Entity(string.IsNullOrWhiteSpace(name) ? "Entity" : name);
            ComponentInstance? main = null;
            if (componentTypes.Count == 0)
            {
                main = factory.CreateDefaultComponent();
                if (main != null)
                {
                    main.Id = document.AllocateComponentId();
                    entity.AddComponent(main);
                }
            }
            foreach (string typeName in componentTypes)
            {
                if (ComposeComponent(document, entity, factory, typeName, out ComponentInstance? component) is { } error)
                {
                    return new CreatePlan(null, Array.Empty<ISceneChange>(), error);
                }
                foreach (ComponentInstance dependency in DependenciesFor(document, entity, factory, component!))
                {
                    entity.AddComponent(dependency);
                }
                entity.AddComponent(component!);
                main ??= component;
            }
            // エンティティの id は検証が通ってから採番する。
            entity.Id = document.AllocateEntityId();
            entity.TypeLabel = main?.Type.Name ?? string.Empty;
            entity.ActiveComponent = main;
            return new CreatePlan(entity, new ISceneChange[] { new CreateEntity(entity, parent, index ?? count) }, null);
        }

        // ===== 付け替え =====

        /// <summary>
        /// <paramref name="entity"/> を <paramref name="newParent"/>(None = ルート)の <paramref name="index"/>(null = 末尾)へ付け替える計画。
        /// 自分自身や自分の子孫の下へは入れない(木が循環して文書から外れる)。index は「自分を外した後の並び」での位置
        /// (<see cref="ReparentEntity"/> は外してから入れる)で、範囲外は拒否する。親も位置も変わらなければ変更なし(空の計画)。
        /// </summary>
        public static Plan PlanReparent(EntityDocument document, EntityId entity, EntityId newParent, int? index = null)
        {
            if (!document.Index.TryGetEntity(entity, out _))
            {
                return Plan.Fail($"entity {entity.Value} not found");
            }
            if (ReparentProblem(document, entity, newParent) is { } problem)
            {
                return Plan.Fail(problem);
            }
            bool sameParent = document.Index.ParentOf(entity) == newParent;
            int count = ChildCount(document, newParent) - (sameParent ? 1 : 0);
            if (index is { } requested && (requested < 0 || requested > count))
            {
                return Plan.Fail($"index {requested} is out of range (0..{count})");
            }
            int at = index ?? count;
            if (sameParent && document.IndexInParent(entity) == at)
            {
                return new Plan(Array.Empty<ISceneChange>(), null);
            }
            return new Plan(new ISceneChange[] { new ReparentEntity(entity, newParent, at) }, null);
        }

        /// <summary>付け替えられない理由(できるなら null)。アウトライナーのドロップ可否も同じ判定を使う。</summary>
        public static string? ReparentProblem(EntityDocument document, EntityId entity, EntityId newParent)
        {
            if (!newParent.IsValid)
            {
                return null;
            }
            if (!document.Index.TryGetEntity(newParent, out _))
            {
                return $"parent entity {newParent.Value} not found";
            }
            for (EntityId cursor = newParent; cursor.IsValid; cursor = document.Index.ParentOf(cursor))
            {
                if (cursor == entity)
                {
                    return newParent == entity
                        ? "an entity cannot be its own parent"
                        : $"entity {newParent.Value} is a descendant of {entity.Value} (the hierarchy would loop)";
                }
            }
            return null;
        }

        // ===== コンポーネント =====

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
        public static bool CanAddComponent(Entity entity, EntityFactory factory, string typeName)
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

        /// <summary>指定型のコンポーネントを requires 解決込みで足す計画(依存 → 主の順の変更列)。</summary>
        public static AddComponentPlan PlanAddComponent(EntityDocument document, Entity entity, EntityFactory factory, string typeName)
        {
            if (ComposeComponent(document, entity, factory, typeName, out ComponentInstance? component) is { } error)
            {
                return new AddComponentPlan(null, Array.Empty<ComponentInstance>(), Array.Empty<ISceneChange>(), error);
            }
            IReadOnlyList<ComponentInstance> dependencies = DependenciesFor(document, entity, factory, component!);
            var changes = new List<ISceneChange>(dependencies.Count + 1);
            foreach (ComponentInstance dependency in dependencies)
            {
                changes.Add(new AddComponentChange(entity.Id, dependency));
            }
            changes.Add(new AddComponentChange(entity.Id, component!));
            return new AddComponentPlan(component, dependencies, changes, null);
        }

        /// <summary>
        /// 指定型のコンポーネントを requires 解決込みで足し、足したもの(型不明・DisallowMultiple の衝突なら null)を返す。
        /// 依存も含めて 1 回で適用する = Undo 1 段・Changed 通知 1 回。
        /// </summary>
        public static ComponentInstance? AddComponent(EntityDocument document, Entity entity, EntityFactory factory, string typeName)
        {
            AddComponentPlan plan = PlanAddComponent(document, entity, factory, typeName);
            if (plan.Error != null)
            {
                return null;
            }
            document.ApplyLocalChanges(plan.Changes, "Add Component");
            return plan.Component;
        }

        /// <summary>
        /// コンポーネントを取り除く計画。Prefab の個体由来のコンポーネントは、レベルでは「取り除いた上書き」として記録される
        /// (文書の拡張が変更を観測して記録する)。文書ごとの追加の制約(Prefab エディタのネスト内は消せない等)は呼び手が持つ。
        /// </summary>
        public static Plan PlanRemoveComponent(Entity entity, ComponentInstance component)
        {
            if (!entity.Components.Contains(component))
            {
                return Plan.Fail($"component {component.Id.Value} is not on entity {entity.Id.Value}");
            }
            return new Plan(new ISceneChange[] { new RemoveComponentChange(entity.Id, component) }, null);
        }

        // ===== 適用 =====

        /// <summary>
        /// 計画を文書へ 1 回で適用する入口(Undo 1 段)。<paramref name="selection"/> を渡すと(エディタ)、消える個体とその子孫を
        /// **同じ Undo の単位の中で、適用より先に**選択から外す。選択は履歴に積まれるので、適用の後に外すと別エントリになり、
        /// Ctrl+Z 1 回では選択だけが戻って個体が戻らない。先に外せば Undo は 個体の復元 → 再選択 の順になる。
        /// アウトライナーの削除・外からの操作(エディタで開いているレベル)が同じこれを通る。
        /// </summary>
        public static void Apply(EntityDocument document, IReadOnlyList<ISceneChange> changes, string label, ISelectionService? selection = null)
        {
            if (changes.Count == 0)
            {
                return;
            }
            HashSet<Entity>? doomed = selection != null ? RemovedEntities(document, changes) : null;
            if (doomed is not { Count: > 0 } || selection == null)
            {
                document.ApplyLocalChanges(changes, label);
                return;
            }
            using (document.Undo.BeginScope(label))
            {
                selection.SetSelection(selection.Selection.Where(item => item is not Entity selected || !doomed.Contains(selected)).ToList());
                document.ApplyLocalChanges(changes, label);
            }
        }

        /// <summary>変更列で文書から消える個体(削除される個体とその子孫)。</summary>
        private static HashSet<Entity> RemovedEntities(EntityDocument document, IReadOnlyList<ISceneChange> changes)
        {
            var result = new HashSet<Entity>(ReferenceEqualityComparer.Instance);
            void Collect(Entity entity)
            {
                if (result.Add(entity))
                {
                    foreach (Entity child in entity.Children)
                    {
                        Collect(child);
                    }
                }
            }
            foreach (ISceneChange change in changes)
            {
                if (change.Kind == SceneChangeKind.Deleted && document.Index.TryGetEntity(change.Entity, out Entity entity))
                {
                    Collect(entity);
                }
            }
            return result;
        }

        // ===== 内部 =====

        private static int ChildCount(EntityDocument document, EntityId parent) =>
            parent.IsValid
                ? document.Index.TryGetEntity(parent, out Entity p) ? p.Children.Count : 0
                : document.Asset.Entities.Count;

        /// <summary>
        /// 型を作り、足せるか検査して id を振る(失敗なら理由)。計画の段階で id を採番する = 適用しない計画(dry-run・失敗)でも
        /// 採番は進む(番号が飛ぶだけ。id は密である必要が無く、文書の内容は変わらない)。
        /// </summary>
        private static string? ComposeComponent(EntityDocument document, Entity entity, EntityFactory factory, string typeName,
            out ComponentInstance? component)
        {
            component = null;
            if (factory.Registry.Find(typeName) == null)
            {
                return $"unknown component type '{typeName}'";
            }
            if (!factory.IsCreatableComponent(typeName) || factory.CreateComponent(typeName) is not { } created)
            {
                return $"'{typeName}' is not a component that can be added (abstract, or not derived from EntityComponent)";
            }
            if (!CanAddComponent(entity, factory, typeName))
            {
                return $"{typeName} allows only one per entity (DisallowMultiple) and the entity already has one";
            }
            created.Id = document.AllocateComponentId();
            component = created;
            return null;
        }

        /// <summary>主コンポーネントの requires のうち、自分自身・既存のどれでも満たされないものを作る(id 採番済み)。</summary>
        private static IReadOnlyList<ComponentInstance> DependenciesFor(EntityDocument document, Entity entity, EntityFactory factory,
            ComponentInstance component)
        {
            var result = new List<ComponentInstance>();
            foreach (ZnClass required in factory.RequiredComponentClasses(component.Type))
            {
                bool satisfied = factory.DerivesFrom(component.Type, required.Name);
                foreach (ComponentInstance existing in entity.Components)
                {
                    satisfied |= factory.DerivesFrom(existing.Type, required.Name);
                }
                foreach (ComponentInstance pending in result)
                {
                    satisfied |= factory.DerivesFrom(pending.Type, required.Name);
                }
                if (satisfied || factory.CreateComponent(required.Name) is not { } dependency)
                {
                    continue;
                }
                dependency.Id = document.AllocateComponentId();
                result.Add(dependency);
            }
            return result;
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
    }
}
