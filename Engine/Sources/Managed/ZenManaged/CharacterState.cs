using System.Numerics;

namespace ZenManaged;

/// <summary>キャラクターの接地状態(C++ zen::PhysicsGroundState と値一致)。</summary>
public enum CharacterGroundState
{
    OnGround = 0,   // 歩ける地面の上(ジャンプ可の判定に使う)
    OnSteepGround,  // maxSlope を超える急斜面の上(支えにならない=滑る)
    NotSupported,   // 接触はあるが支えられていない(壁ずり等)
    InAir,          // 空中
}

/// <summary>キャラクターの今の状態(前の固定ステップの結果)。</summary>
public readonly struct CharacterState
{
    public Vector3 Position { get; init; }       // カプセル中心
    public Vector3 Velocity { get; init; }       // ソルバが補正した実効速度
    public CharacterGroundState GroundState { get; init; }
    public Vector3 GroundNormal { get; init; }
    public Vector3 GroundVelocity { get; init; } // 動く足場の速度
}
