using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン(<see cref="WorldAsset"/>)内の 1 オブジェクトを表すモデル層の要素。
    /// アウトライナーはこれを直接ラップして表示する(旧 Outliner 用 DTO は廃止)。
    /// 将来エンジン(C++)連携が入ったら、ここに実体への参照や ID を持たせる。
    /// </summary>
    public sealed class Entity
    {
        public string Name { get; set; } = string.Empty;

        /// <summary>「Type」列に出す種別ラベル(例: コンポーネント/クラス名)。空なら既定推定。</summary>
        public string TypeLabel { get; set; } = string.Empty;

        /// <summary>選択時に Details などへ渡す任意ペイロード(例: PropertyDocument)。</summary>
        public object? Payload { get; set; }

        /// <summary>子エンティティ(アタッチ階層)。</summary>
        public List<Entity> Children { get; } = new();

        public Entity() { }

        public Entity(string name, params Entity[] children)
        {
            Name = name;
            Children.AddRange(children);
        }
    }
}
