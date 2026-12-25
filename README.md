# 微信 Linux 版的 Wayland 屏幕共享

将系统授权的单个屏幕或窗口显示在一个透明、鼠标可穿透的 X11 窗口里，供微信选择。画面根据有效窗口尺寸等比缩放，过大时降采样，保留四边内容。

## 安装

适用原生微信、Wayland、Xwayland、PipeWire 和支持 ScreenCast 的桌面。Fedora 示例

```sh
sudo dnf install gcc make pkgconf-pkg-config glib2-devel pipewire-devel libX11-devel libXext-devel libXrandr-devel cairo-devel desktop-file-utils fontconfig
make check
./install.sh
```

默认使用 `/opt/wechat/wechat` 和 `/usr/share/applications/wechat.desktop`。可用 `WECHAT_REAL_BIN` 和 `WECHAT_DESKTOP` 指向原始客户端及其菜单文件。安装和卸载以普通用户运行，保留系统文件。旧版全局启动器需单独处理。

## 共享

1. 彻底退出微信，再从菜单或 `~/.local/bin/wechat` 启动。
2. 发起共享。在系统弹窗里选择一个屏幕或窗口，然后在微信的窗口列表里选 **微信共享画面**。
3. 若系统弹窗没有出现，先在终端运行 `~/.local/bin/wechat-share-bridge` 并授权，再打开微信的窗口列表。手动模式用 Ctrl+C 结束。留意桌面录屏指示。

自动唤起依赖 x86-64 客户端实现。微信升级导致自动识别失效时仍可使用手动模式。参见[实现与复测](docs/REVERSE_ENGINEERING.md)。

## 可选字体

- `./install.sh --medium` 让微信对 Noto Sans SC 和 Noto Sans CJK SC 请求使用中等字重。Fedora 可安装 `google-noto-sans-cjk-fonts`。缺少 Medium 时安装器会提示。
- `./install.sh --fontconfig /绝对路径/fonts.conf` 复制自定义规则。文件应包含系统字体配置并使用绝对引用。
- 输入框中的数字、空格、`#` 或 `*` 变灰、间距过大时，可用 `./install.sh --emoji-fallback`。它通过用户目录中的符号链接让 Qt 单独匹配 Noto Color Emoji，普通字符留给正文字体，键帽组合仍可使用表情字体。需要本机已安装彩色 Noto Color Emoji。不会复制字体文件或修改全局配置。
- 可以组合使用，如 `./install.sh --emoji-fallback --medium` 或 `./install.sh --emoji-fallback --fontconfig /绝对路径/fonts.conf`。重装时去掉 `--emoji-fallback` 即可撤销。字体文件位置变化后重新安装。完整退出微信并重开，在输入框比较 `#123-456 * ABC 中文 😊 1️⃣`，无需发送。
- 不加选项重新安装会移除本启动器的字体覆盖。规则仅传递给微信进程及其子进程。卸载用 `./uninstall.sh`。

在 Fedora KDE 上验证过微信 4.1.13.29 的入口识别、桥接窗口读取和 Qt 字形选择。通话中的自动唤起、远端编码效果及其他桌面仍需验证。
