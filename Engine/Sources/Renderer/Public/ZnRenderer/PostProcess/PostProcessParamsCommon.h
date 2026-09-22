#pragma once
#include <ZnRenderer/RendererApi.h> // StaticTypeInfo() を DLL 越しに単一にする(Debug = DLL)
#include <ZnRenderer/PostProcess/PostProcessBlend.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>

/**
* ポストプロセスの設定値(Params)の共通形式。各 Effect の Params は同ディレクトリの XxxParams.h(1 Effect 1 ファイル)。
* 描画パス(Renderer/Private/Post)と同じモジュールに置き、オーサリング側(RenderIntegration の Effect コンポーネント)と
* 描画側が同じ struct を使う。設計: Docs/Design/PostProcessRegistry.md / PostProcessVolume.md。
*
* ---- ポストプロセス設定の共通形式(BloomParams / AutoExposureParams / TonemapParams と、
*      ExposureParams / DepthOfFieldParams / MotionBlurParams) ----
* - **上書き(Override)できる項目は `override_` + 項目名 の `bool : 1` を持つ**(名前は項目と完全一致。
*   `override_##name` でマクロから引けるようにするための規約で、通常の camelCase の例外)。
*   フラグは struct の先頭に 1 か所へまとめ(間に他の型を挟むと格納単位が分かれて詰まらない)、**1 バイトの値
*   (bool / uint8 の enum)はその直後に続ける**。フラグの格納単位は整列 1 なので、隣が float だと 3 バイトのパディングが
*   入り、隣が 1 バイトの値ならそのパディングを共有できる(先頭か末尾かではなく「小さいメンバ同士を隣に」が効く)。
* - 型は `bool : 1 { false }`。`uint8_t : 1` にしない(代入が下位 1 ビットへの切り詰めになる / 反射は bool : 1 だけ対応)。
*   初期化子も外さない(波括弧なしの既定初期化でフラグが不定値になり、合成時の上書きがランダムになる)。
* - フラグは「この設定を下位の設定へ重ねるとき、その項目を上書きするか」。読むのは BlendOverridden の **src 側だけ**で、
*   描画パスは値しか読まない(解決済みの設定ではフラグに意味はない)。
* - フラグを持たない項目は品質・方針・カメラ光学の値で、Volume 等からは上書きしない。
* - `BlendOverridden(dst, src, alpha)`: src のフラグが立っている項目だけ dst を src へ alpha ぶん寄せる
*   (0 = dst のまま / 1 = src)。dst 側のフラグは変えない。補間の意味は pp::BlendLinear / BlendStep / BlendReciprocal で明示する。
* - 集成体の位置指定初期化(`T{ a, b }`)は先頭がフラグになるので使わない —— 指示付き初期化(`T{ .mode = ... }`)を使う。
* - struct には `ZNRENDERER_API` を付ける(StaticTypeInfo を Renderer DLL から export。付けないと Debug で他モジュールがリンクできない)。
*/
