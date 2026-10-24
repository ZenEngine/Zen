#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnMesh/MeshTypes.h>

#include <cstddef>
#include <cstdint>
#include <ZnCore/Containers/Span.h>
#include <vector>

namespace zen
{
    /**
     * メッシュ要素に付ける任意の dense 属性チャンネルです。
     *
     * ストレージを確保する前から論理サイズだけを持てます。実データは最初の Set() で
     * 遅延確保され、written mask によって「値が明示的に設定された要素」を追跡します。
     * これにより、未使用チャンネルを軽く保ちながら、検証時には「未設定」と
     * 「デフォルト値が設定済み」を区別できます。
     *
     * @tparam T 属性値の型です。
     */
    template<typename T>
    class MeshAttributeChannel final
    {
    public:
        using ValueType = T;

        /** 値、written mask、論理サイズ、予約容量をすべて消去します。 */
        void Clear()
        {
            _size = 0;
            _reservedCapacity = 0;
            _values.clear();
            _written.clear();
        }

        /** チャンネルが実体化済みの場合はストレージを予約します。 */
        void Reserve(size_t capacity)
        {
            if (_reservedCapacity < capacity)
                _reservedCapacity = capacity;

            if (HasStorage())
            {
                _values.reserve(capacity);
                _written.reserve(capacity);
            }
        }

        /** チャンネルの論理要素数を変更します。 */
        void Resize(size_t size)
        {
            _size = size;
            if (HasStorage())
            {
                _values.resize(size);
                _written.resize(size, 0);
            }
        }

        /** 値が未設定の論理要素を 1 つ追加します。 */
        void PushDefault()
        {
            ++_size;
            if (HasStorage())
            {
                _values.emplace_back();
                _written.push_back(0);
            }
        }

        /** 要素に値を設定します。必要ならこの時点でストレージを実体化します。 */
        void Set(size_t index, const T& value)
        {
            ZEN_EXPECTS(index < _size);
            EnsureStorage();
            _values[index] = value;
            _written[index] = 1;
        }

        /** 論理サイズを変えずに、要素を未設定としてマークします。 */
        void Unset(size_t index)
        {
            ZEN_EXPECTS(index < _size);
            if (HasStorage())
                _written[index] = 0;
        }

        /** 要素に明示的な値が設定されている場合に true を返します。 */
        [[nodiscard]] bool Has(size_t index) const noexcept
        {
            return index < _size && HasStorage() && _written[index] != 0;
        }

        /** 設定済みの値を返します。呼び出し前に Has(index) が true である必要があります。 */
        [[nodiscard]] const T& Get(size_t index) const noexcept
        {
            ZEN_EXPECTS(index < _size);
            ZEN_EXPECTS(Has(index));
            return _values[index];
        }

        /** 設定済みの値を返します。未設定の場合は fallback を返します。 */
        [[nodiscard]] T GetOr(size_t index, const T& fallback) const
        {
            return Has(index) ? _values[index] : fallback;
        }

        /** 論理要素数を返します。 */
        [[nodiscard]] size_t Size() const noexcept { return _size; }

        /** チャンネルのストレージが実体化されている場合に true を返します。 */
        [[nodiscard]] bool HasAnyValues() const noexcept { return HasStorage(); }

        /** すべての論理要素に値が設定されている場合に true を返します。 */
        [[nodiscard]] bool IsComplete() const noexcept
        {
            if (_size == 0)
                return true;

            if (!HasStorage())
                return false;

            for (uint8_t written : _written)
            {
                if (written == 0)
                    return false;
            }
            return true;
        }

        /**
         * 値と written mask をまとめて差し替えます(保存 codec の読み込み用)。
         *
         * values と written は同じ長さで、論理サイズもその長さになります。
         * 長さ 0 なら「ストレージ未実体化・論理サイズ size」の状態にします。
         */
        void Assign(size_t size, zen::Span<const T> values, zen::Span<const uint8_t> written)
        {
            ZEN_EXPECTS(values.size() == written.size());
            ZEN_EXPECTS(values.empty() || values.size() == size);
            _size = size;
            _values.assign(values.begin(), values.end());
            _written.assign(written.begin(), written.end());
        }

        /** dense な値ストレージを返します。未設定要素にはデフォルト値が入っています。 */
        [[nodiscard]] zen::Span<const T> Values() const noexcept
        {
            return zen::Span<const T>{ _values.data(), _values.size() };
        }

        /** 設定済みかどうかの mask を返します。0 以外なら値が設定済みです。 */
        [[nodiscard]] zen::Span<const uint8_t> WrittenMask() const noexcept
        {
            return zen::Span<const uint8_t>{ _written.data(), _written.size() };
        }

    private:
        [[nodiscard]] bool HasStorage() const noexcept { return !_values.empty(); }

        void EnsureStorage()
        {
            if (HasStorage())
            {
                if (_values.size() != _size)
                {
                    _values.resize(_size);
                    _written.resize(_size, 0);
                }
                return;
            }

            if (_reservedCapacity > 0)
            {
                _values.reserve(_reservedCapacity);
                _written.reserve(_reservedCapacity);
            }

            _values.resize(_size);
            _written.resize(_size, 0);
        }

        size_t _size{};
        size_t _reservedCapacity{};
        std::vector<T> _values{};
        std::vector<uint8_t> _written{};
    };
}
