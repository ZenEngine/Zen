#pragma once

// グラフィクスモジュール用のプリコンパイル済みヘッダ = 共有 ZenPCH + RHI ファサード。
//
// <ZnRhi/Rhi.h> は D3D12 バックエンドの公開ヘッダ(DeviceD3D12.h 等)経由で d3d12.h / dxgi1_6.h を
// 引き込み、その先の COM/RPC 連鎖(unknwn.h -> rpc.h)が重い。実測(MSVC, 1 TU あたり):
//   empty 0.046s / rpc.h 0.278s / Windows.h 0.276s / d3d12.h 0.314s
// つまり d3d12.h のコスト(+0.27s)のほぼ全ては rpc.h/COM 連鎖であり、WIN32_LEAN_AND_MEAN では
// 消せない(COM が必須のため)。Rhi.h を引く TU ごとにこれを払うので、ここで 1 モジュール 1 回に畳む。
//
// 置き場は Rhi/Public。RHI に(推移的にでも)依存するモジュールからしか解決できないので、
// RHI を使わないモジュールが誤ってこれを PCH に指定することは構造的に起きない。
// 素の ZenPCH.h のままにして、無関係な d3d12 を PCH に持ち込まないこと。

#include <ZenPCH.h>

#include <ZnRhi/Rhi.h>
