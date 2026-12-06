# 第三方组件声明

> 占位文档 —— P6 公开发布前补全逐文件审计。

| 组件 | 许可证 | 可否随包分发 | 说明 |
|---|---|---|---|
| OBS Studio（libobs） | GPL-2.0-or-later | 可以 | 插件链接 libobs，因此插件同样为 GPL-2.0 |
| NVIDIA Video Effects SDK（Maxine） | NVIDIA SDK 许可 | 仅限用户自行安装 | 不再随包分发运行库与模型 |
| NVIDIA RTX Video SDK（nvngx_vsr.dll） | NVIDIA RTX SDKs License | 仅 full-rtx 包，需附许可文本 | 不进 Git，不入纯逻辑包 |
| NVIDIA Optical Flow SDK（NVOF） | NVIDIA SDK 许可 | 驱动自带 | 不随包分发任何文件 |
| NVIDIA Video Codec SDK（NVENC） | NVIDIA SDK 许可 | 驱动自带 | 不随包分发任何文件 |
| FFmpeg | LGPL-2.1+ / GPL-2.0 | 可以 | 仅用于封装，注意编译选项 |
| Qt 6 | LGPL-3.0 | 动态链接 | 由 OBS 提供 |

## 不随包分发的组件

`nvngx_dlssnr.dll`、`nvngx_dlss.dll`、NGX 核心 `nvngx.dll` 永远不打包。
`nvngx_vsr.dll` 只出现在手动组装的 full-rtx 包中，来源必须是 RTX Video SDK，并附带许可文本。
