using Xunit;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;

namespace ZenEditor.Tests
{
    /// <summary>
    /// カメラ速度段階(camera.speed 1..8)のエディタ側複製(ViewportService)とツールバー VM の往復。
    /// 送信(console command)は未接続なので走らない=状態機械だけを検証する。
    /// </summary>
    public class ViewportCameraSpeedTests
    {
        [Fact]
        public void SliderValue_RoundTripsThroughService_AndClamps()
        {
            var service = new ViewportService();
            var vm = new ViewportViewModel(service);
            Assert.Equal(4, service.CameraSpeed); // 既定 = ランタイムの CVar 既定と一致
            Assert.Equal(4.0, vm.CameraSpeed);

            vm.CameraSpeed = 6.0;
            Assert.Equal(6, service.CameraSpeed);

            vm.CameraSpeed = 42.0; // Slider 外からの異常値もサービスでクランプ
            Assert.Equal(ViewportService.CameraSpeedMax, service.CameraSpeed);

            service.SetCameraSpeed(0);
            Assert.Equal(ViewportService.CameraSpeedMin, service.CameraSpeed);
        }

        [Fact]
        public void RemoteChange_UpdatesReplica_WithoutResend()
        {
            var service = new ViewportService();
            int changed = 0;
            service.CameraSpeedChanged += () => changed++;

            service.ApplyRemoteCameraSpeed(7); // ランタイム発(RMB+ホイール)
            Assert.Equal(7, service.CameraSpeed);
            Assert.Equal(1, changed);

            service.ApplyRemoteCameraSpeed(7); // 同値 = エコー抑止(イベントも出ない)
            Assert.Equal(1, changed);
        }
    }
}
