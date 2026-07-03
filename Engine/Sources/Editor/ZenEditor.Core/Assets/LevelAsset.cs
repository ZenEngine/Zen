using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 1 シーン(レベル/ワールド)を表すアセット。<see cref="Entity"/> のツリーを保持する。
    /// ツリーの編集(追加/削除/移動)は <see cref="LevelDocument"/>(唯一の編集入口)が行う。
    /// </summary>
    public class LevelAsset : Asset
    {
        /// <summary>レベルの表示名(アウトライナーのルート行に出す)。</summary>
        public string Name { get; set; } = string.Empty;

        /// <summary>レベル直下のエンティティ。各 <see cref="Entity"/> はさらに子を持てる。</summary>
        public List<Entity> Entities { get; } = new();
    }
}
