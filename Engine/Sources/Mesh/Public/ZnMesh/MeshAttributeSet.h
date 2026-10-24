#pragma once

#include <ZnMesh/MeshTypes.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

namespace zen
{
    /**
     * C++ の値型 → MeshAttributeType の対応です。
     *
     * 任意属性の Set/Get はこの対応で型タグを検査するため、対応表に無い型は使えません。
     */
    template<typename T>
    struct MeshAttributeTypeOf;

    template<> struct MeshAttributeTypeOf<float> { static constexpr MeshAttributeType value = MeshAttributeType::Float; };
    template<> struct MeshAttributeTypeOf<MeshTexCoord2f> { static constexpr MeshAttributeType value = MeshAttributeType::Float2; };
    template<> struct MeshAttributeTypeOf<Vector3f> { static constexpr MeshAttributeType value = MeshAttributeType::Float3; };
    template<> struct MeshAttributeTypeOf<LinearColor> { static constexpr MeshAttributeType value = MeshAttributeType::Float4; };
    template<> struct MeshAttributeTypeOf<int32_t> { static constexpr MeshAttributeType value = MeshAttributeType::Int32; };
    template<> struct MeshAttributeTypeOf<uint32_t> { static constexpr MeshAttributeType value = MeshAttributeType::UInt32; };

    /**
     * 任意属性チャンネルを指すハンドルです。
     *
     * 要素種別(kind)と、その種別の属性セット内での添字を持ちます。
     * 名前で FindCustomAttribute() した結果を保持しておき、ホットループでは名前検索を避けてください。
     */
    struct MeshAttributeHandle final
    {
        MeshElementKind kind{ MeshElementKind::Point };
        uint32_t index{ kInvalidMeshElementIndex };

        [[nodiscard]] constexpr bool IsValid() const noexcept { return index != kInvalidMeshElementIndex; }
        [[nodiscard]] friend constexpr bool operator==(const MeshAttributeHandle& a, const MeshAttributeHandle& b) noexcept
        {
            return a.kind == b.kind && a.index == b.index;
        }
        [[nodiscard]] friend constexpr bool operator!=(const MeshAttributeHandle& a, const MeshAttributeHandle& b) noexcept
        {
            return !(a == b);
        }
    };

    /**
     * 1 種類の要素に付く、名前付き任意属性チャンネルの集合です。
     *
     * 固定スキーマ(法線/UV/カラー/スキン)に無い属性 — 頂点ペイント用の追加チャンネル、
     * polygon 単位の LOD ヒント、polygon group のユーザーデータなど — をここに載せます。
     * 値は型タグ付きの生バイト(little-endian POD)で持ち、MeshAttributeChannel と同じく
     * 最初の Set() までストレージを実体化せず、written mask で「未設定」を区別します。
     *
     * 論理要素数(ElementCount)は所有者(MeshDescriptor)が要素追加に合わせて伸ばします。
     * 同名チャンネルは 1 本だけです(同名・同型の Add() は既存を返し、同名・別型は失敗)。
     */
    class MeshAttributeSet final
    {
    public:
        struct Channel final
        {
            String name{};
            MeshAttributeType type{ MeshAttributeType::Float };
            std::vector<std::byte> values{};   // stride × ElementCount(実体化前は空)
            std::vector<uint8_t> written{};    // ElementCount(実体化前は空)

            [[nodiscard]] uint32_t Stride() const noexcept { return MeshAttributeTypeSize(type); }
            [[nodiscard]] bool HasStorage() const noexcept { return !written.empty(); }
        };

        /** 全チャンネルを削除し、論理要素数を 0 にします。 */
        void Clear();

        /** 論理要素数はそのまま、実体化済みチャンネルのストレージを予約します。 */
        void Reserve(size_t elementCapacity);

        /** 論理要素数を変更します(実体化済みチャンネルは追随)。 */
        void Resize(size_t elementCount);

        /** 未設定の要素を 1 つ追加します。 */
        void PushDefault();

        /**
         * チャンネルを追加して添字を返します。
         *
         * 同名・同型が既にあればその添字を返します。同名・別型なら kInvalidMeshElementIndex を返し何もしません。
         */
        [[nodiscard]] uint32_t Add(StringView name, MeshAttributeType type);

        /** 名前でチャンネルを探します。無ければ kInvalidMeshElementIndex。 */
        [[nodiscard]] uint32_t Find(StringView name) const noexcept;

        [[nodiscard]] size_t ChannelCount() const noexcept { return _channels.size(); }
        [[nodiscard]] size_t ElementCount() const noexcept { return _elementCount; }
        [[nodiscard]] const Channel& GetChannel(uint32_t channel) const noexcept
        {
            ZEN_EXPECTS(channel < _channels.size());
            return _channels[channel];
        }
        [[nodiscard]] zen::Span<const Channel> Channels() const noexcept
        {
            return zen::Span<const Channel>{ _channels.data(), _channels.size() };
        }

        /** 生バイトで値を設定します(value は Stride() バイト)。必要ならストレージを実体化します。 */
        void SetRaw(uint32_t channel, size_t element, const void* value);

        /** 要素に値が設定されているか。 */
        [[nodiscard]] bool Has(uint32_t channel, size_t element) const noexcept;

        /** 設定済みの値の先頭アドレス(Stride() バイト)。Has() が true であること。 */
        [[nodiscard]] const void* GetRaw(uint32_t channel, size_t element) const noexcept;

        /** 型を検査して値を設定します。 */
        template<typename T>
        void Set(uint32_t channel, size_t element, const T& value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            ZEN_EXPECTS(channel < _channels.size());
            ZEN_EXPECTS(_channels[channel].type == MeshAttributeTypeOf<T>::value);
            ZEN_EXPECTS(sizeof(T) == _channels[channel].Stride());
            SetRaw(channel, element, &value);
        }

        /** 型を検査して設定済みの値を返します。Has() が true であること。 */
        template<typename T>
        [[nodiscard]] const T& Get(uint32_t channel, size_t element) const noexcept
        {
            static_assert(std::is_trivially_copyable_v<T>);
            ZEN_EXPECTS(channel < _channels.size());
            ZEN_EXPECTS(_channels[channel].type == MeshAttributeTypeOf<T>::value);
            return *static_cast<const T*>(GetRaw(channel, element));
        }

        /** 型を検査して値を返します。未設定なら fallback。 */
        template<typename T>
        [[nodiscard]] T GetOr(uint32_t channel, size_t element, const T& fallback) const noexcept
        {
            return Has(channel, element) ? Get<T>(channel, element) : fallback;
        }

        /**
         * 値と written mask をまとめて差し替えます(保存 codec の読み込み用)。
         * values は stride × written.size() バイト。written が空なら未実体化にします。
         */
        void AssignRaw(uint32_t channel, zen::Span<const std::byte> values, zen::Span<const uint8_t> written);

    private:
        void EnsureStorage(Channel& channel);

        std::vector<Channel> _channels{};
        size_t _elementCount{ 0 };
        size_t _reservedCapacity{ 0 };
    };
}
