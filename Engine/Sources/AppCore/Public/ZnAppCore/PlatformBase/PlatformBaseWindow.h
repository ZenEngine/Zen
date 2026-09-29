#pragma once

#include <ZnCore/Strings/String.h>
#include <ZnAppCore/AppCoreApi.h>
#include <cstdint>
#include <memory>
#include <ZnAppCore/PlatformBase/InputTypes.h>

namespace zen
{
    /**
    * @brief ウィンドウ生成時のパラメータ
    */
    /** 窓の画面モード(ユーザー設定の Display.Mode。Docs/Design/UserSettings.md §5)。排他フルスクリーンはサポートしない。 */
    enum class WindowDisplayMode : uint8_t
    {
        Windowed,   ///< 枠付きの窓(width × height はクライアント領域)
        Borderless, ///< 枠なしでモニターいっぱい(全画面はこれ)
    };

    struct WindowCreateInfo final
    {
        int32_t width{ 1280 };
        int32_t height{ 720 };
        bool resizable{ true };
        bool maximized{ false };
        // 画面外に生成する。エディタ埋め込み(--embedded)で、SetParent される前に窓が一瞬
        // トップレベルとして既定位置に現れる「フラッシュ」を防ぐ(発見は可視でよいので画面外で足りる)。
        bool offscreen{ false };
        const char8_t* title{ u8"Untitled" };
        /** 画面モード。offscreen(埋め込み)のときは無視して Windowed。 */
        WindowDisplayMode displayMode{ WindowDisplayMode::Windowed };
    };

    class IWindowEventListener;

    class ZNAPPCORE_API PlatformBaseWindow
    {
    public:
        virtual ~PlatformBaseWindow() noexcept = default;

        virtual void Show() = 0;
        /** ウィンドウを非表示にする(破棄しない。再 Show 可能。クローズ手順は所有者が OnCloseRequested で担う)。 */
        virtual void Hide() = 0;

        /**
        * OS 上で実際に表示されているか。自プロセスの Show/Hide だけでなく、埋め込み先(エディタ等の
        * 外部プロセス)がこの窓を隠した場合も false を返す。描画ループが「隠れた窓を描かない」判定に使う。
        */
        [[nodiscard]] virtual bool IsVisibleOnScreen() const { return true; }
		virtual void* GetWindowHandle() const noexcept = 0;

        /** クライアント領域のサイズ(物理ピクセル)を取得する。 */
        virtual void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const = 0;

        /** このウィンドウが乗るモニタのDPIスケール(96dpi=1.0、150%=1.5)。 */
        [[nodiscard]] virtual float GetDpiScale() const = 0;

        /**
        * ペン(ペンタブレット)の筆圧 0..1。最後のポインタがペンでなければ 1(マウスは常に全圧 = 従来どおり)。
        * Windows は WM_POINTER* から読む(WindowsWindow)。他プラットフォームは既定 1。
        */
        [[nodiscard]] virtual float GetPenPressure() const { return 1.0f; }
        /** 最後のポインタ入力がペンだったか(筆圧の表示/切替の判断用)。 */
        [[nodiscard]] virtual bool IsPenActive() const { return false; }

        /** クライアント領域のカーソル形状を設定する(WM_SETCURSOR等で再適用される)。 */
        virtual void SetCursorShape(CursorShape shape) = 0;

        /**
        * IME の合成/候補窓の位置(クライアント座標・物理px。x,y=キャレット左上、height=行高)。
        * テキスト編集中のリスナーが毎フレーム(またはキャレット移動時)呼ぶ。既定は no-op。
        */
        virtual void SetImeCompositionPosition(float /*x*/, float /*y*/, float /*height*/) {}
        /** タイトル(UTF-8)。 */
        virtual void SetTitle(StringView /*title*/) {}

        /** 実行中に画面モード・大きさを変える(Windowed のときの width × height はクライアント領域)。できない環境は false。 */
        virtual bool SetDisplayMode(WindowDisplayMode /*mode*/, int32_t /*width*/, int32_t /*height*/) { return false; }

        /** イベントリスナーを登録する(所有しない)。解除はnullptrを渡す。 */
        void SetEventListener(IWindowEventListener* listener) noexcept { _eventListener = listener; }
        [[nodiscard]] IWindowEventListener* GetEventListener() const noexcept { return _eventListener; }

    protected:
        IWindowEventListener* _eventListener{ nullptr };
    };
}