#pragma once

namespace zen
{
    template<typename To, typename From>
    To NarrowCast(From&& from)
    {
        // std::forward<From>(from)を使うために<utility>をincludeしなくて済むように、static_cast<From&&>(from)にしておきます。
        return static_cast<To>(static_cast<From&&>(from));
    }
}