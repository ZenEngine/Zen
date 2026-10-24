#pragma once

// Zen Core のプリコンパイル済みヘッダ(Core.sharpmake.cs の PrecompHeader)。
// Core の全 TU に force-include され、ここに載せたヘッダは 1 回だけ事前コンパイルされる。
//
// 収録基準: (1) 重い/Core 全域で多用 (2) 安定(滅多に編集しない) (3) 土台。
// 注意: ここに載せたヘッダを編集すると Core 全体が再コンパイルされる。変動の激しいヘッダ
// (Logging/Reflection 等、依存が重く進化中のもの)は意図的に外している。
// IWYU とは独立: 各 .cpp は自分が使うヘッダを明示 include したままでよい(PCH は速度最適化で、
// それらの include を安くするだけ)。PCH 無しでもビルドは成立する。

// --- 標準ライブラリ(不変・重い・Core 全域で多用) ---
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <new>
#include <limits>
#include <memory>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <array>
#include <vector>
#include <string_view>
#include <algorithm>

// --- ZnCore 土台(安定・engine ユビキタス) ---
#include <ZnCore/CoreApi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
