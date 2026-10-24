#pragma once

// テストモジュール用のプリコンパイル済みヘッダ = 共有 ZenPCH + GoogleTest。
//
// gtest は include ツリー合計 26k 行規模のテンプレート主体ヘッダで、テストモジュールは
// unity(JumboBuild)を無効にしているため、各テスト .cpp が個別に丸ごと展開してしまう。
// ここに載せてモジュールごとに 1 回だけ事前コンパイルし、その重複展開を無くす。
//
// gmock は未使用のため入れない(使い始めたらここに追加する)。
// 置き場は Testing モジュール(Export・ヘッダのみ)。gtest 依存のヘッダを Core の公開面に
// 置かないための隔離で、TestingProject を依存に張ったモジュール(= テスト)からしか見えない。

#include <ZenPCH.h>

#include <gtest/gtest.h>
