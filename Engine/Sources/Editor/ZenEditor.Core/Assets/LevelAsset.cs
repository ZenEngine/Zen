namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 1 シーン(レベル/ワールド)を表すアセット。<see cref="Entity"/> のツリーを保持する。
    /// ツリーの編集(追加/削除/移動)は <see cref="EntityDocument"/>(唯一の編集入口)が行う。
    /// 中身(エンティティ・拡張ブロブ・スキーマ bind・永続 DTO)は <see cref="EntityAsset"/> と共通で、
    /// Prefab 資産も同じ基底に乗って**同一の hydrate/capture 経路**を通る。
    /// </summary>
    [AssetType("Zen.Level")]
    public class LevelAsset : EntityAsset
    {
    }
}
