#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/CoreTypes.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/AssertionMacros.h>
#include <cmath>
#include <optional>

namespace zen
{
    struct Vector3f final
    {
    public:
        /// パフォーマンスの観点からパラメータは初期化されていません。
        Vector3f() noexcept = default;

        explicit Vector3f(Forceinit_t) noexcept;

        /**
        * @brief すべての成分をひとつの値で初期化するコンストラクタ。
        *
        * @param value すべての値をvalueで初期化
        */
        explicit Vector3f(float value) noexcept;

        /**
        * @brief 各成分をそれぞれの値で初期化するコンストラクタ。
        *
        * @param[in] x X成分
        * @param[in] y Y成分
        * @param[in] z Z成分
        */
        Vector3f(float x, float y, float z) noexcept;

        Vector3f(const Vector3f& other) noexcept = default;
        Vector3f& operator=(const Vector3f& other) noexcept = default;
        Vector3f(Vector3f&& other) noexcept = default;
        Vector3f& operator=(Vector3f&& other) noexcept = default;
        ~Vector3f() noexcept = default;

        [[nodiscard]] Vector3f operator-() const noexcept;
        [[nodiscard]] Vector3f operator+(const Vector3f& v) const noexcept;
        [[nodiscard]] Vector3f operator-(const Vector3f& v) const noexcept;
        [[nodiscard]] Vector3f operator*(const Vector3f& v) const noexcept;
        [[nodiscard]] Vector3f operator*(float scale) const noexcept;
        [[nodiscard]] Vector3f operator/(const Vector3f& v) const noexcept;
        [[nodiscard]] Vector3f operator/(float scale) const noexcept;

        [[nodiscard]] bool operator==(const Vector3f& v) const noexcept;
        [[nodiscard]] bool operator!=(const Vector3f& v) const noexcept;
        float& operator[](int32_t index) noexcept;
        [[nodiscard]] float operator[](int32_t index) const noexcept;

        Vector3f& operator+=(const Vector3f& v) noexcept;
        Vector3f& operator-=(const Vector3f& v) noexcept;
        Vector3f& operator*=(const Vector3f& v) noexcept;
        Vector3f& operator/=(const Vector3f& v) noexcept;

        friend Vector3f operator*(float scale, const Vector3f& v) noexcept;

        void SetX(float x) noexcept;
        void SetY(float y) noexcept;
        void SetZ(float z) noexcept;

        [[nodiscard]]
        float GetX() const noexcept;

        [[nodiscard]]
        float GetY() const noexcept;

        [[nodiscard]]
        float GetZ() const noexcept;

        /**
        * @brief ベクトルの大きさを求めます。
        *
        * @return ベクトルの大きさ
        */
        [[nodiscard]] float Length() const noexcept;

        /**
        * @brief ベクトルの大きさの二乗を求めます。
        *
        * @return ベクトルの大きさの二乗
        */
        [[nodiscard]] float LengthSquared() const noexcept;

        /**
        * @brief 正規化したベクトルを返します。高速化のために０除算のチェックを行いません。
        *
        * @pre ベクトルの長さが0より大きくなければいけません。
        */
        [[nodiscard]] Vector3f NormalizedUnsafe() const noexcept;

        /**
        * @brief 正規化したベクトルを返します。長さがゼロ・非有限(NaN/inf)なら fallback を返します。
        *
        * 失敗時に黙ってゼロを返す API は置かない(ゼロベクトルが下流へ流れて発見が遅れる)。
        * 既定値は呼び手が明示する: NormalizedOr(Vector3f::Zero) / NormalizedOr(cameraForward)。
        */
        [[nodiscard]] Vector3f NormalizedOr(const Vector3f& fallback) const noexcept;

        /**
        * @brief 正規化したベクトルを返します。長さがゼロ・非有限なら std::nullopt。
        */
        [[nodiscard]] std::optional<Vector3f> TryNormalized() const noexcept;

        /**
        * @brief 長さの二乗が 1 ± tolerance に収まるか(assert・テスト用)。
        */
        [[nodiscard]] bool IsNormalized(float tolerance = Math::NormalizedTolerance) const noexcept;


        [[nodiscard]] bool IsNearlyZero(float absoluteTolerance = Math::KindaSmallNumber) const noexcept;

        /**
        * @brief 二点間の距離を計算します。
        */
        [[nodiscard]] static float Distance(const Vector3f& v1, const Vector3f& v2) noexcept;

        /**
        * @brief 二点間の距離の二乗を計算します。
        *
        * @param [in] v ベクトル
        *
        * @return 二点間の距離の二乗
        */
        [[nodiscard]] static float DistanceSquared(const Vector3f& v1, const Vector3f& v2) noexcept;

        /**
        * @brief 2つのベクトルのリニア補完します。
        */
        [[nodiscard]] static Vector3f Lerp(const Vector3f& v1, const Vector3f& v2, float t) noexcept;

        /**
        * @brief 外積を計算します。
        *
        * @param [in] v1 一つ目のベクトル
        * @param [in] v2 二つ目のベクトル
        *
        * @return 外積
        */
        [[nodiscard]] static Vector3f Cross(const Vector3f& v1, const Vector3f& v2) noexcept;

        /**
        * @brief 内積を計算します。
        *
        * @param [in] v1 一つ目のベクトル
        * @param [in] v2 二つ目のベクトル
        *
        * @return 内積
        */
        [[nodiscard]] static float Dot(const Vector3f& v1, const Vector3f& v2) noexcept;

        /**
        * @brief 反射ベクトルを求めます。
        *
        * @param[in] direction 入射ベクトル
        * @param[in] normal ミラーする対象のベクトル
        *
        * return 反射ベクトル
        */
        [[nodiscard]] static Vector3f Reflect(const Vector3f& direction, const Vector3f& normal) noexcept;

        /**
        * @brief 二つのベクトルのなす角を求めます
        *
        * @param[in] v1 ベクトル1
        * @param[in] v2 ベクトル2
        *
        * @return 二つのベクトルのなす角
        */
        [[nodiscard]] static float AngleBetween(const Vector3f& v1, const Vector3f& v2) noexcept;

        /** (0,0,0) */
        ZNCORE_API static const Vector3f Zero;
        /** (1,1,1) */
        ZNCORE_API static const Vector3f One;
        /** (0,0,-1) */
        ZNCORE_API static const Vector3f Forward;
        /** (0,0,1) */
        ZNCORE_API static const Vector3f Backward;
        /** (-1,0,0) */
        ZNCORE_API static const Vector3f Left;
        /** (1,0,0) */
        ZNCORE_API static const Vector3f Right;
        /** (0,1,0) */
        ZNCORE_API static const Vector3f Up;
        /** (0,-1,0) */
        ZNCORE_API static const Vector3f Down;

    private:
        float _x; ///< ベクトルのX成分
        float _y; ///< ベクトルのY成分
        float _z; ///< ベクトルのZ成分
    };

    ZEN_FORCEINLINE Vector3f::Vector3f(Forceinit_t) noexcept
        : Vector3f{ 0.0f }
    {
    }

    ZEN_FORCEINLINE Vector3f::Vector3f(const float value) noexcept
        : Vector3f{ value, value, value }
    {
    }

    ZEN_FORCEINLINE Vector3f::Vector3f(const float x, const float y, const float z) noexcept
        : _x{ x }
        , _y{ y }
        , _z{ z }
    {
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator-() const noexcept
    {
        return{ -_x, -_y, -_z };
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator+(const Vector3f& v) const noexcept
    {
        return{ _x + v._x, _y + v._y, _z + v._z };
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator-(const Vector3f& v) const noexcept
    {
        return{ _x - v._x, _y - v._y, _z - v._z };
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator*(const Vector3f& v) const noexcept
    {
        return{ _x * v._x, _y * v._y, _z * v._z };
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator*(const float scale) const noexcept
    {
        return{ _x * scale, _y * scale, _z * scale };
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator/(const Vector3f& v) const noexcept
    {
        return{ _x / v._x, _y / v._y, _z / v._z };
    }

    ZEN_FORCEINLINE Vector3f Vector3f::operator/(float scale) const noexcept
    {
        const float inverseScale{ 1.0f / scale };
        return{ _x * inverseScale, _y * inverseScale, _z * inverseScale };
    }

    ZEN_FORCEINLINE bool Vector3f::operator==(const Vector3f& v) const noexcept
    {
        return (_x == v._x && _y == v._y && _z == v._z);  // NOLINT(clang-diagnostic-float-equal)
    }

    ZEN_FORCEINLINE bool Vector3f::operator!=(const Vector3f& v) const noexcept
    {
        return (_x != v._x || _y != v._y || _z != v._z);  // NOLINT(clang-diagnostic-float-equal)
    }

    ZEN_FORCEINLINE float& Vector3f::operator[](const int32_t index) noexcept
    {
        ZEN_EXPECTS_MSG(0 <= index && index <= 2, u8"IndexOutOfRange: index=%d", index);
        if (index == 0) {
            return _x;
        }
        else if (index == 1) {
            return _y;
        }
        else {
            return _z;
        }
    }

    ZEN_FORCEINLINE float Vector3f::operator[](const int32_t index) const noexcept
    {
        ZEN_EXPECTS_MSG(0 <= index && index <= 2, u8"IndexOutOfRange: index=%d", index);
        if (index == 0) {
            return _x;
        }
        else if (index == 1) {
            return _y;
        }
        else {
            return _z;
        }
    }

    ZEN_FORCEINLINE Vector3f& Vector3f::operator+=(const Vector3f& v) noexcept
    {
        _x += v._x;
        _y += v._y;
        _z += v._z;
        return *this;
    }

    ZEN_FORCEINLINE Vector3f& Vector3f::operator-=(const Vector3f& v) noexcept
    {
        _x -= v._x;
        _y -= v._y;
        _z -= v._z;
        return *this;
    }

    ZEN_FORCEINLINE Vector3f& Vector3f::operator*=(const Vector3f& v) noexcept
    {
        _x *= v._x;
        _y *= v._y;
        _z *= v._z;
        return *this;
    }

    ZEN_FORCEINLINE Vector3f& Vector3f::operator/=(const Vector3f& v) noexcept
    {
        _x /= v._x;
        _y /= v._y;
        _z /= v._z;
        return *this;
    }

    ZEN_FORCEINLINE Vector3f operator*(const float scale, const Vector3f& v) noexcept
    {
        return v * scale;
    }


    ZEN_FORCEINLINE float Vector3f::GetX() const noexcept
    {
        return _x;
    }

    ZEN_FORCEINLINE float Vector3f::GetY() const noexcept
    {
        return _y;
    }

    ZEN_FORCEINLINE float Vector3f::GetZ() const noexcept
    {
        return _z;
    }

    ZEN_FORCEINLINE void Vector3f::SetX(const float x) noexcept
    {
        _x = x;
    }

    ZEN_FORCEINLINE void Vector3f::SetY(const float y) noexcept
    {
        _y = y;
    }

    ZEN_FORCEINLINE void Vector3f::SetZ(const float z) noexcept
    {
        _z = z;
    }

    ZEN_FORCEINLINE float Vector3f::Length() const noexcept
    {
        return Math::Sqrt(LengthSquared());
    }

    ZEN_FORCEINLINE float Vector3f::LengthSquared() const noexcept
    {
        return _x * _x + _y * _y + _z * _z;
    }

    ZEN_FORCEINLINE Vector3f Vector3f::NormalizedUnsafe() const noexcept
    {
        const float invLength{ 1.0f / Length() };
        ZEN_ASSERT(!Math::IsNearlyZero(invLength));
        return *this * invLength;
    }

    ZEN_FORCEINLINE std::optional<Vector3f> Vector3f::TryNormalized() const noexcept
    {
        // glam と同じ判定: 1/length が有限かつ正のときだけ成功。長さ 0・NaN は割る前に弾く
        // (0 で割る式を書くと、最適化で定数が伝わったときに MSVC が C4723 を出す)。
        const float length{ Length() };
        if (!(length > 0.0f))
        {
            return std::nullopt;
        }
        const float invLength{ 1.0f / length };
        if (!(std::isfinite(invLength) && invLength > 0.0f))
        {
            return std::nullopt;
        }
        return *this * invLength;
    }

    ZEN_FORCEINLINE Vector3f Vector3f::NormalizedOr(const Vector3f& fallback) const noexcept
    {
        const std::optional<Vector3f> normalized{ TryNormalized() };
        return normalized.has_value() ? *normalized : fallback;
    }

    ZEN_FORCEINLINE bool Vector3f::IsNormalized(const float tolerance) const noexcept
    {
        return Math::Abs(LengthSquared() - 1.0f) <= tolerance;
    }

    ZEN_FORCEINLINE bool Vector3f::IsNearlyZero(const float absoluteTolerance) const noexcept
    {
        return Math::IsNearlyZero(_x, absoluteTolerance) && Math::IsNearlyZero(_y, absoluteTolerance) && Math::IsNearlyZero(_z, absoluteTolerance);
    }

    ZEN_FORCEINLINE float Vector3f::Distance(const Vector3f& v1, const Vector3f& v2) noexcept
    {
        return (v2 - v1).Length();
    }

    ZEN_FORCEINLINE float Vector3f::DistanceSquared(const Vector3f& v1, const Vector3f& v2) noexcept
    {
        return (v2 - v1).LengthSquared();
    }

    ZEN_FORCEINLINE Vector3f Vector3f::Lerp(const Vector3f& v1, const Vector3f& v2, float t) noexcept
    {
        return v1 * (1.0f - t) + (v2 * t);
    }

    ZEN_FORCEINLINE Vector3f Vector3f::Cross(const Vector3f& v1, const Vector3f& v2) noexcept
    {
        return
        {
            (v1._y * v2._z - v1._z * v2._y),
            (v1._z * v2._x - v1._x * v2._z),
            (v1._x * v2._y - v1._y * v2._x)
        };
    }

    ZEN_FORCEINLINE float Vector3f::Dot(const Vector3f& v1, const Vector3f& v2) noexcept
    {
        return v1._x * v2._x + v1._y * v2._y + v1._z * v2._z;
    }

    ZEN_FORCEINLINE Vector3f Vector3f::Reflect(const Vector3f& direction, const Vector3f& normal) noexcept
    {
        return direction - normal * Vector3f::Dot(normal, direction) * 2.0f;
    }

    ZEN_FORCEINLINE float Vector3f::AngleBetween(const Vector3f& v1, const Vector3f& v2) noexcept
    {
        return Math::Acos(Vector3f::Dot(v1, v2) / Math::Sqrt(v1.LengthSquared() * v2.LengthSquared()));
    }
}
