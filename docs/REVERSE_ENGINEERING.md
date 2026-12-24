# 共享窗口的边界

微信内置的采集器读取 X11 窗口。`src/wechat_share_hook.c` 在 x86-64 上匹配特定的显示环境查询，等桥接窗口绘制出第一帧再让微信枚举。用 `WECHAT_SHARE_DEBUG=1 ~/.local/bin/wechat` 可查看入口匹配情况。匹配成功只表示发现了相关代码。

`src/portal.c` 请求用户授权的单路视频。`src/bridge.c` 通过 XRandR 获取显示区域，使用实际映射的窗口尺寸绘制。窗口尺寸变化时重新计算比例。分数缩放下，流的物理尺寸可能超过 Xwayland 的可读区域，强制超出边界可能令 XShmGetImage 返回 BadMatch。

环境变量 `WECHAT_BRIDGE_MAX_WIDTH`、`WECHAT_BRIDGE_MAX_HEIGHT` 可限制画布上限。默认均为 0，跟随显示区域。`WECHAT_BRIDGE_TITLE` 可替换窗口标题。自动模式用共享内存连接估算微信是否仍在读取，首次等待约 60 秒，读取结束后约 7 秒退出。客户端更改读取方式或系统限制访问 /proc 时请用手动模式。

## 复测

`make check` 验证用户级安装、字体选项、参数转发和卸载。另在隔离的 KDE 会话里让原生 Wayland 测试窗口显示四个不同色块和动态中心，分别用 XGetImage、XShmGetImage 读取桥接窗口。测试整屏、横竖屏、连续改变窗口大小、取消以及重新发起共享。四角均应可见，中心应持续更新。检查停止后运行目录内的 .xid 和 .state 是否消失。

此方法依赖合成器正确处理透明窗口、X11 形状和全屏请求。多屏混合缩放及仅提供 DMA-BUF 的后端需要额外验证。授权的内容会经过 X11，使用时请注意同一 X 会话内其他客户端的访问范围。
