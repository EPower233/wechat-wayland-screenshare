# 微信 Linux 4.x (`xwechat`) 屏幕共享逆向分析报告

本文档详细记录了对微信 Linux 4.x (`/opt/wechat/wechat`) 屏幕共享链路的逆向发现，以及本补丁如何在不修改原二进制、不降低原生 Wayland 画质的前提下实现无感屏幕共享。

---

## 1. 聊天截图 vs 音视频屏幕共享：两套割裂的实现

对 `/opt/wechat/wechat` 的只读数据段 (`.rodata`) 与代码段 (`.text`) 交叉引用分析表明，微信内部有两套互不相干的抓屏代码：

1. **聊天截图 (`Alt+A`)**：内部检查 `XDG_SESSION_TYPE == "wayland"`，但仅硬编码调用了 GNOME Mutter 私有 D-Bus 接口 `org.gnome.Mutter.ScreenCast` 与 `org.gnome.Mutter.DisplayConfig`，未对接跨桌面标准的 `org.freedesktop.portal.ScreenCast`。
2. **VoIP 通话屏幕共享**：静态链接了 `third_party/webrtc/modules/desktop_capture`：
   - 仅包含 `screen_capturer_x11.cc`、`window_capturer_x11.cc`、`window_list_utils.cc`、`shared_x_display.cc`、`x_server_pixel_buffer.cc`；
   - **未开启 `WEBRTC_USE_PIPEWIRE` 编译宏**；
   - 在 `webrtc::DesktopCapturer::IsRunningUnderWayland()` 中依次判断 `getenv("XDG_SESSION_TYPE")` 前缀是否为 `"wayland"` 以及 `getenv("WAYLAND_DISPLAY")` 是否非空；一旦判定为 Wayland，`CreateRawScreenCapturer` 和 `CreateRawWindowCapturer` 直接返回 `nullptr`。

---

## 2. 核心陷阱一：为什么只 Hook `IsRunningUnderWayland()` 会导致「第一遍空白」且「遮挡系统弹窗」？

如果仅拦截 `DesktopCapturer::IsRunningUnderWayland()` 并在其中拉起桥接器，实测会出现两个严重问题：
1. **第一次点「共享屏幕」时，微信的『选择共享的画面』列表永远是空的，关掉点第二次才能识别**；
2. **微信弹出的深灰色『选择共享的画面』窗口带有置顶属性 (`Qt::WindowStaysOnTopHint`)，把后面弹出的 KDE 系统选屏框死死挡住**，导致用户根本看不见系统授权弹窗。

追踪 `DesktopCaptureOptions::CreateDefault()` 的全部调用点后定位到了真正的调用时序：

```mermaid
sequenceDiagram
    participant User as 用户点击「共享屏幕」
    participant Picker as 微信选窗列表构建器 (直连路径)
    participant Hook as libwechat_share_hook.so
    participant Bridge as wechat-share-bridge
    participant Stream as 微信正式推流器 (DesktopCapturer)

    User->>Picker: 1. 点击「共享屏幕」(此时置顶黑框尚未创建!)
    Picker->>Picker: DesktopCaptureOptions::CreateDefault()
    Picker->>Hook: SharedXDisplay::CreateDefault() -> XOpenDisplay(NULL) -> getenv("DISPLAY")
    Note over Hook,Bridge: 栈帧匹配成功！在微信黑框弹出前率先拉起桥接器
    Hook->>Bridge: 启动 wechat-share-bridge --auto 并等待流就绪
    Bridge->>User: 系统弹出 ScreenCast 选屏窗口 (无任何遮挡)
    User->>Bridge: 选定显示器/窗口并点击「共享」
    Bridge->>Bridge: PipeWire 首帧渲染至 X11 Pixmap -> 写入 state="streaming"
    Bridge-->>Hook: 放行 XOpenDisplay
    Picker->>Picker: 直接调用 WindowCapturerX11::CreateRawWindowCapturer() (绕过了 IsRunningUnderWayland!)
    Picker->>Picker: GetSourceList() 首次即枚举到桥接画布并截取首帧彩色缩略图
    Picker->>User: 2. 显示『选择共享的画面』，第一遍直接可选
    User->>Stream: 3. 选中画布点击「共享」
    Stream->>Hook: DesktopCapturer::IsRunningUnderWayland() -> getenv("WAYLAND_DISPLAY")
    Hook-->>Stream: 返回 NULL (放行 X11 推流，同时不影响 Qt6 原生 Wayland!)
```

- **根因**：微信构建选窗列表时，直接调用了 `ScreenCapturerX11::CreateRawScreenCapturer` 与 `WindowCapturerX11::CreateRawWindowCapturer`，**完全绕过了外层的 `DesktopCapturer::IsRunningUnderWayland()`**！等 `IsRunningUnderWayland()` 被调用时，选窗列表早就枚举完毕（0 个窗口）并且置顶黑框已经画在屏幕上了。
- **解法**：在更早的必经入口 `SharedXDisplay::CreateDefault() -> XOpenDisplay(NULL) -> getenv("DISPLAY")` 处拦截并同步等待 GStreamer 首帧就绪（通过 `ximagesink` 的 `Gst.PadProbeType.BUFFER` 探针确保第一帧真实桌面像素已写入 X11 Pixmap 后再写 `streaming` 状态），即可做到**零遮挡、一次点亮**。

---

## 3. 核心陷阱二：静态链接 `libX11.a` 与 `/proc/sysvipc/shm` 推流状态监测

通过 `readelf -d /opt/wechat/wechat` 检查动态依赖表可见，微信**并未动态链接 `libX11.so.6` 或 `libXext.so.6`**，而是将它们静态编译进了主程序中：
- 这使得外部无法通过常规 PLT 拦截 `XOpenDisplay` 或推流循环中的 `XShmGetImage`。
- **入口识别（无硬编码偏移的跨版本方案）**：
  - 在 `hook_init()` 中通过 `dl_iterate_phdr` 定位主程序 `.rodata` 中的 `"Unable to open display\0"`（来自 `shared_x_display.cc`）与 `"WAYLAND_DISPLAY\0"`；
  - 在 `.text` 中扫描指向这两处字符串的 RIP 相对寻址 `lea` 指令，自动反推出当前微信版本中 `SharedXDisplay::CreateDefault` 调用 `XOpenDisplay` 的返回地址，以及静态 `XOpenDisplay` 内部调用 `getenv@plt("DISPLAY")` 的返回地址；
  - 运行时通过 `-fno-omit-frame-pointer` 与 `__builtin_frame_address(0)` 先自检 `fp[1] == ret`，再在当前栈帧安全区间 `fp[20..44]` 中核对上层返回地址，耗时 `<2ms` 且不受微信小版本更新影响。
- **推流结束自动回收**：
  - 虽然 `XShmGetImage` 被静态链接，但 `XServerPixelBuffer::Init()` 在开始共享时会通过 glibc 调用 `shmget` + `shmat` 创建一块 `width × height × 4` 字节的 SysV 共享内存段，同时被 `wechat` 与 `Xwayland` 挂载（`nattch >= 2`）；停止共享时 `XServerPixelBuffer::Release()` 立即将其卸载销毁。
  - 桥接器每隔 2 秒读取 `/proc/sysvipc/shm`，检查是否存在 `uid` 匹配、`cpid` 指向 `/wechat`、`nattch >= 2` 且字节数匹配的共享内存段，一旦共享停止约 5 秒后自动关闭 PipeWire 会话并退出进程。

---

## 4. 消除桌面「无限套娃」与保留全分辨率 RGB 像素

为了让 WebRTC 的 `GetWindowList()` (`window_list_utils.cc`) 正常识别桥接窗口，窗口必须同时满足：
- `map_state == IsViewable (2)` 且 `WM_STATE == NormalState (1)`（因此**不能最小化**，最小化变成 `IconicState (3)` 会被立即过滤，且 KWin `Unmap` 窗口后抓帧会报 `BadMatch`）；
- `_NET_WM_WINDOW_TYPE` 包含 `_NET_WM_WINDOW_TYPE_NORMAL`。

在此前提下，`wechat-share-bridge` 对该 X11 窗口施加了：
- `set_decorated(False)` + `set_opacity(0.0)` (`_NET_WM_WINDOW_OPACITY = 0`)：Wayland 合成器在渲染屏幕与录制 ScreenCast 流时完全跳过全透明窗口，**彻底消除全屏共享时的「镜中镜无限套娃」**，而 XWayland 的离屏重定向画布（Redirected Backing Pixmap）依然保留 100% 原始 RGB 像素供 `XServerPixelBuffer` 读取；
- `input_shape_combine_region(cairo.Region())` + `set_accept_focus(False)`：空 XShape 输入区域使所有鼠标和键盘事件 100% 穿透到底层窗口；
- 在 `pipewiresrc` 与 `videoconvert` 之间插入系统内存 `video/x-raw` `capsfilter`，避免 Intel Xe / AMD 核显默认协商平铺 `DMA-BUF` 导致 CPU 转换失败；当输出分辨率与源分辨率一致（最高 `2560×1600`）时直接跳过 `videoscale` 原画直出。
