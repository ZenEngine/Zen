using System.Collections.Generic;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン(<see cref="LevelAsset"/>)内の 1 オブジェクトを表すモデル層の要素。
    /// アウトライナーはこれを直接ラップして表示する(旧 Outliner 用 DTO は廃止)。
    /// 将来エンジン(C++)連携が入ったら、ここに実体への参照や ID を持たせる。
    /// </summary>
    public sealed class Entity
    {
        /// <summary>世界内で安定なエンティティ ID(採番は EntityDocument)。既定 None。参照等価の代わりに同定/同期に使う。
        /// set は EntityDocument が採番/adoption 時に使う(編集は document 経由が原則)。</summary>
        public EntityId Id { get; set; }

        /// <summary>このエンティティの変更世代(編集/同期の版管理用。変更ごとに更新)。</summary>
        public uint Revision { get; set; }

        public string Name { get; set; } = string.Empty;

        /// <summary>
        /// 永続の可視フラグ(Docs/Design/EntityVisibility.md)。レベル/Prefab に保存され cook にも乗る
        /// (ゲームでも消える)。既定 true。エディタの一時非表示(Outliner の目アイコン)はここではなく
        /// <c>IEntityVisibilityService</c>(保存しない・PIE に影響しない)。階層合成(親が隠れていれば子も)は
        /// 同サービスが導出する。編集は <c>SetEntityVisible</c>(Undo 可)経由が原則。
        /// </summary>
        public bool Visible { get; set; } = true;

        /// <summary>
        /// アウトライナーのフォルダ(Docs/Design/OutlinerFolders.md)。<c>/</c> 区切りのパス、空 = フォルダ無し。
        /// **エディタ専用の整理**: transform の親子にも、ランタイム/cook にも影響しない。状態(ロック/非表示等)も持たない。
        /// **親(持ち主)の中の**フォルダ: ルートならレベルのフォルダ、子なら親エンティティのフォルダ。親が変わると外れる
        /// (<c>ReparentEntity</c>)。編集は <c>SetEntityFolder</c>(Undo 可)経由。
        /// </summary>
        public string FolderPath { get; set; } = string.Empty;

        /// <summary>
        /// このエンティティの子を整理するフォルダのうち、明示的に作ったもの(空のフォルダも残る)。子の <see cref="FolderPath"/> が
        /// 指すフォルダは、ここに無くても出る。レベルのルートの分は <see cref="EntityAsset.Folders"/>。
        /// 編集は <c>AddEntityFolder</c> / <c>RemoveEntityFolder</c>(持ち主 = このエンティティ)経由。
        /// </summary>
        public List<string> ChildFolders { get; } = new();

        /// <summary>「Type」列に出す種別ラベル(例: コンポーネント/クラス名)。空なら既定推定。</summary>
        public string TypeLabel { get; set; } = string.Empty;

        /// <summary>選択時に Details などへ渡す任意ペイロード(レガシ/モック用。例: PropertyDocument)。</summary>
        public object? Payload { get; set; }

        /// <summary>
        /// このエンティティを生成した所有者のマーカ(非 null = **派生エンティティ**)。Core は中身を解釈しない
        /// (例: Prefab モジュールが「どのインスタンスのどのノードか」を入れる)。
        /// <para>
        /// 規約: **派生エンティティは永続化しない**(<see cref="EntityAssetPersistence.Capture"/> が除外し、所有者が
        /// <see cref="EntityAsset.Extensions"/> のブロブから再構築する)。マージ済みの結果を保存すると、
        /// 元テンプレートの更新を伝播する手段が原理的に失われる。
        /// </para>
        /// </summary>
        public object? DerivedFrom { get; set; }

        /// <summary>このエンティティが所有するコンポーネント(動的型)。<b>フラット</b>(Unity 同様、コンポーネント間に
        /// 階層は持たない)。transform の親子は <see cref="Children"/>(エンティティ階層)で表す。C++ Entity._components 相当。</summary>
        public List<ComponentInstance> Components { get; } = new();

        /// <summary>コンポーネント一覧パネルで現在選択中=Details に出すコンポーネント。</summary>
        public ComponentInstance? ActiveComponent { get; set; }

        /// <summary>コンポーネントを末尾へ追加する(フラット)。</summary>
        public void AddComponent(ComponentInstance component) => Components.Add(component);

        /// <summary>コンポーネントを取り除く(フラット)。AddComponent の逆。</summary>
        public bool RemoveComponent(ComponentInstance component)
        {
            if (!Components.Remove(component))
            {
                return false;
            }
            if (ReferenceEquals(ActiveComponent, component))
            {
                ActiveComponent = null;
            }
            return true;
        }

        /// <summary>子エンティティ(transform 親子 = エンティティ階層。Unity の GameObject 親子相当)。</summary>
        public List<Entity> Children { get; } = new();

        public Entity() { }

        public Entity(string name, params Entity[] children)
        {
            Name = name;
            Children.AddRange(children);
        }
    }
}
