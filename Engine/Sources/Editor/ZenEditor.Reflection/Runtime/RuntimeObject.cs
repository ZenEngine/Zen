namespace ZenEditor.Reflection.Runtime
{
    /// <summary>
    /// ランタイム実体(C++ エンジン側エンティティ)のエディタ側ミラー。<see cref="ZnObject"/> に
    /// ランタイムの <see cref="Handle"/>(マップテーブルのキー)を足したもの。編集は write-through で
    /// プロパティ通知を出し、<see cref="RuntimeSync"/> がそれをランタイムへ送る/受ける。
    /// </summary>
    public sealed class RuntimeObject : ZnObject
    {
        private RuntimeObject(ZnClass cls, StructValue values, long handle)
            : base(cls, values, ObjectId.New())
        {
            Handle = handle;
        }

        /// <summary>
        /// ランタイム側エンティティのハンドル(双方のマップテーブルを突き合わせるキー)。符号付きで、
        /// Capcom 流の規約では **ツール生成=正 / ランタイム生成=負**(ID 衝突回避)。割当の本実装は将来。
        /// </summary>
        public long Handle { get; }

        /// <summary>スキーマ既定で実体化する(ランタイムにエンティティが居る前提でハンドルを紐付け)。</summary>
        public static RuntimeObject Create(TypeRegistry registry, ZnClass cls, long handle) =>
            new(cls, DefaultValues.ForClass(registry, cls), handle);

        /// <summary>既存値ストレージから実体化する(ランタイムから受けた初期スナップショット等)。</summary>
        public static RuntimeObject FromValues(ZnClass cls, StructValue values, long handle) =>
            new(cls, values, handle);
    }
}
