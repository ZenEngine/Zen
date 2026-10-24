namespace ZenEditor.Core.Assets
{
    /// <summary>シーン取り込みが扱うアニメーション系 artifact の種別。</summary>
    public enum SceneAnimationKind
    {
        /// <summary>骨格(authoring artifact 'ZSKA' → SkeletonAsset)。</summary>
        Skeleton,
        /// <summary>アニメクリップ(authoring artifact 'ZANA' → AnimClipAsset)。</summary>
        Clip,
    }

    /// <summary>
    /// 外部ツール(Fbx2Asset 等)が出す Skeleton / AnimClip の authoring artifact を最終アセット(C# source:
    /// ZTFS payload+bulk)へ組み立てる役。<see cref="ISceneMeshComposer"/> のアニメーション版で、
    /// AssetSystemV2 の三態(source→cook→product)にこれらの型を乗せる境界。実装は Mesh モジュール
    /// (型を知る側)が提供し、無い構成(ヘッドレス/テスト)では artifact は採用されない。
    /// </summary>
    public interface ISceneAnimationComposer
    {
        /// <summary>種別の wire 型 ID(既存アセットとの型突き合わせ用。真実は型の [AssetType])。</summary>
        AssetTypeId TypeIdOf(SceneAnimationKind kind);

        /// <summary>この wire 型をこの composer が所有するか(取り込みの .znasset 走査から除外する判定)。</summary>
        bool Owns(AssetTypeId assetTypeId);

        /// <summary>
        /// artifact を source アセットのバイト列へ組む。id は最終アセットの identity(新規採番 or 既存引き継ぎ)、
        /// editorMetadata は封筒の取り込み記録、skeleton は Clip の骨格参照(Skeleton には無視)。
        /// artifact が種別に合わない(magic 不一致)は null。
        /// </summary>
        byte[]? Compose(SceneAnimationKind kind, byte[] artifact, string name, AssetId id, string? editorMetadata,
            AssetId skeleton = default);

        /// <summary>
        /// 既存アセット(実パス)の artifact だけを差し替え、identity と編集プロパティ(EditorOnly 参照等)を
        /// 保って同じ場所へ焼き直す。旧形式(product 直置き)の既存は source 形式へ移行する(AssetId 維持)。
        /// skeleton(有効時)は Clip の骨格参照を上書きする。型不一致・artifact 不正は false。
        /// </summary>
        bool MergeReimport(SceneAnimationKind kind, string existingRealPath, byte[] artifact, string? editorMetadata,
            AssetId skeleton = default);

        /// <summary>
        /// 旧形式(ツール product が source を兼ねていた時代)の既存ファイルを source 形式へその場で移行する
        /// (AssetId/封筒メタデータ/編集プロパティ維持)。既に source 形式なら何もせず false。
        /// </summary>
        bool MigrateLegacyInPlace(string existingRealPath);
    }
}
