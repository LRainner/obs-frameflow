# 分发设计

## 目标

- 主包保持纯净：不包含任何 NVIDIA 二进制，仓库里也不存
- 需要 NVIDIA 加速的用户可以二选一：
  - 自己安装官方运行时，插件自动探测
  - 下载带 RTX VSR 运行时的全量包，安装器负责放到正确位置
- 所有 NVIDIA 文件都不进 Git，只出现在 Release 资产里

## 包类型

| 包 | 文件名 | 体积 | 内容 |
|---|---|---|---|
| 纯逻辑包 | `frameflow-<ver>-win64.zip` | 约 100 KB | 插件 DLL、effect、locale、文档，不含任何 NVIDIA 文件 |
| RTX 全量包 | `frameflow-<ver>-win64-full-rtx.zip` | 约 60 MB | 纯逻辑包内容 + `nvngx_vsr.dll` + 安装脚本 + NVIDIA 许可 |

`frameflow-<ver>-win64.zip` 由 CI 自动构建。
`frameflow-<ver>-win64-full-rtx.zip` 由维护者在本地用 `tools/package-full-rtx.ps1` 组装，手动上传到同一个 Release。

## 后端与包矩阵

| 后端 | 纯逻辑包 | RTX 全量包 | 说明 |
|---|---|---|---|
| Lanczos | 内置 | 内置 | 无外部依赖 |
| Maxine 1.3（VideoSuperRes） | 可用 | 可用 | 用户从 NGC 解压到 `data\maxine` |
| Maxine 0.7.6（SuperRes） | 可用 | 可用 | 用户运行 NVIDIA 官方安装器 |
| RTX VSR（feature 16） | 可用（需手动放 DLL） | 开箱可用 | DLL 必须与 `obs64.exe` 同目录 |

Maxine 运行时**不做全量包**：Maxine 的许可限制在公开包中再分发，官方安装器和 NGC 本来就是面向终端用户的获取渠道。

## 纯逻辑包安装

1. 解压到 `C:\ProgramData\obs-studio\plugins\frameflow\`
2. 按需要准备运行时：
   - Maxine 0.7.6：运行 NVIDIA Video Effects 安装器
   - Maxine 1.3：NGC 下载后解压到 `data\maxine\`，确保存在 `data\maxine\bin\NVVideoEffects.dll`
   - RTX VSR：自己拿到 RTX Video SDK 的 `nvngx_vsr.dll`，放到 `obs64.exe` 同目录，或运行全量包里的安装脚本
3. 重启 OBS

## RTX 全量包安装

1. 解压到 `C:\ProgramData\obs-studio\plugins\frameflow\`
2. 以管理员身份运行 `install-rtx.ps1`
3. 脚本会：
   - 定位 `obs64.exe` 所在目录（运行中的 OBS、注册表、默认路径）
   - 检查 OBS 是否在运行
   - 校验 `rtx\nvngx_vsr.dll` 的 SHA256
   - 备份同目录下已存在的 `nvngx_vsr.dll`
   - 复制 DLL 到 `bin\64bit`
   - 写入 `frameflow-rtx.json` 记录哈希和版本
4. 重启 OBS

## 卸载

```powershell
.\install-rtx.ps1 -Uninstall
```

只删除 `frameflow-rtx.json` 记录、且哈希匹配的 `nvngx_vsr.dll`；如果之前有备份则恢复。不会碰用户自己放的文件。

## OBS 升级 / 修复

OBS 升级、Steam 校验或修复安装可能删除 `bin\64bit` 下的额外文件。

- 插件启动时检查 `VSR.Available`
- 不可用时在属性面板提示「RTX VSR 运行时未安装或已丢失」，并给出重跑安装脚本的说明
- 不静默假装在用 RTX VSR

## 运行时检测顺序

### Maxine

1. `data\maxine\bin`
2. `NV_VIDEO_EFFECTS_PATH`
3. `%ProgramFiles%\NVIDIA Corporation\NVIDIA Video Effects`

### RTX VSR

1. NGX 核心：驱动路径（`nvngx.dll` 只能从 DriverStore/系统路径加载）
2. feature DLL：`obs64.exe` 同目录的 `nvngx_vsr.dll`
3. 用 `VSR.Available` 判断是否真的可用

## 合规

- `nvngx_vsr.dll` 必须来自 **NVIDIA RTX Video SDK**，不能使用 Maxine 包里的同名文件
- RTX SDK License 允许以目标代码形式随应用分发；包内必须附 NVIDIA 许可文本
- 全量包不进 Git，只作为 Release 资产
- 许可审核未完成前，不发布全量包

## 构建与发布

### CI

- 只构建纯逻辑包
- 产物：`frameflow-<ver>-win64.zip`、`SHA256SUMS.txt`

### 全量包（手动）

```powershell
.\tools\package-full-rtx.ps1 `
  -Version 0.3.0 `
  -LiteDir dist\frameflow `
  -RtxDll <RTX Video SDK 的 nvngx_vsr.dll> `
  -LicenseFile <NVIDIA RTX SDK 许可文本>
```

脚本会生成 `frameflow-<ver>-win64-full-rtx.zip` 和对应的 SHA256 行，维护者手动 `gh release upload`。

## 未决问题

- `nvngx_vsr.dll` 与用户驱动 NGX 核心的版本兼容范围需要固化成检测逻辑
- D3D11↔D3D12 互操作还没做原型，端到端延迟和显存未知
- 全量包的许可审核需要确认 RTX SDK 对 Release 资产的具体要求
- OBS 多种安装形态（官网、Steam、便携版）的路径定位需要实测
