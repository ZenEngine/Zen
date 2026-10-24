namespace ZenEditor.Reflection.Entities
{
    /// <summary>
    /// 派生エンティティ / コンポーネントのマーカ(<c>DerivedFrom</c> に入る不透明な値)が、オブジェクト参照の
    /// **identity** を名乗るための窓口。Core / Reflection は Prefab を知らないので、マーカの実体(Prefab モジュールの
    /// <c>PrefabLink</c>)がこれを実装する。
    ///
    /// identity = 「個体を定義したドキュメントのスコープ(インスタンスの連鎖)+ そのドキュメントでの id」
    /// (<see cref="SceneObjectRef"/> と同じ形)。コンポーネントのスコープは所有 Entity のスコープと**別**でよい
    /// (外側の Prefab が内側の Entity に足したコンポーネント = 外側のスコープ)。
    /// </summary>
    public interface IDerivedIdentity
    {
        /// <summary>
        /// 実体化先のドキュメントから見た Entity のパス(<see cref="SceneObjectRef.EntityPath"/> と同じ形。例 <c>"7/3/2"</c>)。
        /// </summary>
        string IdentityEntityPath { get; }

        /// <summary>コンポーネントのマーカなら、それを定義したドキュメントでのコンポーネント id。Entity のマーカは 0。</summary>
        ulong IdentityComponentId { get; }

        /// <summary>
        /// コンポーネントのマーカなら、それを定義したドキュメントのスコープ(<see cref="SceneObjectRef.ScopePath"/> と同じ形。
        /// 例 <c>"7/3"</c>。実体化先のドキュメント自身が定義したものは空文字)。Entity のマーカは空文字。
        /// </summary>
        string IdentityComponentScope { get; }
    }
}
