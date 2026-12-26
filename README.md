# ClassKit 课堂终端工具箱 v2.0

### 注意：本项目不含本机的防护，建议搭配jiyutrainer使用

基于极域（Mythware）学生端 DMOC 协议与自研受控端 ClassBuddy 的局域网课堂管理工具。ClassKit 运行在作为教师机使用的学生机上，通过极域 UDP 通道或受控端直连，管理机房里的其他终端。极域2019v6豪华版实测可用。

- 作者：烧饼块
- 项目地址：<https://github.com/ShaoBingkuai/jiyuclasskit>
- 版本：2.0
- 许可证：GNU GPL v3（见 `LICENSE`）。窗口行为与注入/分离思路参考并使用了 JiYuTrainer 的 MIT 许可代码，见 `ClassBuddy/LICENSE-JiYuTrainer.txt`。

> 本工具仅用于自己管理的教学 / 实验环境。请遵守所在学校的规定以及当地法律法规，不要用于未经授权的设备或网络。

## 能做什么

### 基础功能（极域 UDP 通道）

- **主机扫描**：按网段并发 ping 并探测端口，自动反查主机名，按 IP 数值排序（本机置顶）；支持 Ctrl / Shift 多选、Ctrl + 滚轮缩放表格、右键菜单。
- **课堂消息**：向选中主机弹出通知窗口。
- **命令**：通过极域解码命令通道下发 `cmd /c` 命令（受单包 UDP 长度限制）。
- **系统操作**：关机 / 重启 / 注销 / 锁屏（带二次确认）。
- **高级**：打开网页（可选 Edge kiosk 全屏）、打开程序、发送文件（本机临时 HTTP 服务下发到目标机桌面或指定目录）、脱离极域控制（结束 StudentMain）。

### 受控端 ClassBuddy

- **一键部署**：经极域通道把受控端下发到学生机 `%TEMP%\ClassBuddy` 并启动，主动向 ClassKit 建立 TCP 直连；受控列显示 **已注入 / 未注入 / 未部署**。
- **广播窗控制**：
  - 接管极域广播窗，默认窗口化为屏幕 3/4 宽 × 4/5 高居中，可拖动、缩放、最小化、最大化（保留标题栏与三个按钮）；
  - 右键菜单 / 系统菜单 / 工具栏与全局热键 `Ctrl+Alt+F` 均可切换 **广播窗口全屏 / 窗口**，效果与极域原生全屏一致；
  - 支持广播窗口置顶、禁止关闭广播窗；
  - 可在 ClassKit 远程控制广播窗全屏 / 窗口 / 置顶，并支持教师锁定广播窗。
- **反控制策略**：拦截黑屏肃静；可切换假桌面、屏蔽驱动、键鼠拦截、反监视、命令执行与电源策略。
- **注入 / 分离 / 卸载**：
  - 「注入/分离」按钮：按选中在线受控机的当前状态取反——已注入的会与极域分离（恢复极域正常但保持与 ClassKit 的连接，显示未注入），未注入的会重新注入；
  - 「卸载受控端」：先分离极域，再退出并删除自身目录，界面回到「未部署」。
- **受控命令**：
  - 选中**一台**在线受控机时为类终端界面，输入与输出都在终端内，命令输出**实时流式回传**（不加长度限制、不设超时，中文按目标代码页增量解码不乱码）；
  - 选中**多台**时为与「命令」页一致的输入界面，无长度限制，仅下发执行，不显示回传。

### 设置与其他

- **设置**栏目：默认网段、极域端口、扫描端口、重试次数（默认 1）、多选发送间隔（默认 0，可填 0~10 的整数或一位小数，单位秒；0 表示多目标同时并发发送）。默认值能用就不用改；调整并保存后才在程序目录生成 `ClassKit.json`，恢复默认则不生成。
- 管理员账号下，ClassKit 与受控端会尝试以管理员权限运行（UAC 取消则继续普通权限运行）。
- 关于窗口、图标、日志导出；日志与操作结果在底部日志区显示。

## 使用方法

1. 从 Release 下载 `ClassKit.exe` 运行（建议右键以管理员身份运行）。程序为单文件，内置受控端文件与图标。
2. 启动后自动识别本机 IP 并填入默认网段；点表头 **扫描**，左侧表格列出在线主机（本机置顶，标「本机」）。
3. 在左表选择目标（Ctrl / Shift 多选），在右侧栏目执行操作：
   - **消息 / 命令 / 系统**：走极域 UDP 通道，适合未部署受控端的机器；
   - **高级**：打开网页和程序、发送文件、杀极域（四个原有功能，用分隔线分组）；
   - **受控端**：
     - 「部署受控端」：给选中机器安装受控端并注入极域，受控列变为「已注入」；
     - 「注入/分离」：选中在线受控机后点击，已注入→分离（变「未注入」，保持连接），未注入→重新注入（变「已注入」）；
     - 「卸载受控端」：分离并删除受控端本体，变回「未部署」；
     - 下方还有广播窗控制按钮组与策略开关；
   - **受控命令**：选中一台变为终端，直接输入命令回车；选中多台变为命令输入框，点「在目标机执行」；
   - **设置**：按需修改默认参数后点「保存设置」；点「恢复默认」清除自定义配置。
4. 表头有 **扫描 / 停止**、本机 IP、已选台数，右上角为 **关于**。

### 部署受控端的注意点

- 学生机需在线且极域学生端正在运行，且能访问教师机的临时 HTTP 端口（部署时 ClassKit 会在本机启动临时文件服务）。
- 首次部署或更新 Hook 版本时，如果学生机上极域还在运行且加载着旧版 Hook DLL，旧文件可能被占用无法覆盖；重启一次极域学生端或重启学生机后再部署即可。
- 停止 / 分离 / 卸载均可随时恢复：分离只是卸载 Hook 并恢复极域原状，受控端进程仍在线；卸载才会删除本体。

## 原理

- **ClassKit**：按学生端 `StudentMain.exe` / `LibBaseTrans.dll` 的 DMOC 协议组包（单包 UDP，默认端口 4705），实现扫描、弹消息、执行命令、电源控制等；同时提供一个轻量 TCP 服务（`cbnet.py`，默认端口 47500）供受控端直连。
- **部署**：通过极域命令通道让目标机用 PowerShell 从 ClassKit 的临时 HTTP 服务下载 3 个文件（`ClassBuddyAgent.exe`、`ClassBuddyHook.dll`、`CBLoader.exe`）到 `%TEMP%\ClassBuddy` 并启动 Agent。
- **注入**：Agent 发现 `StudentMain.exe` 后，用 `NtOpenProcess` + 远程线程 `LoadLibraryW` 把 `ClassBuddyHook.dll` 注入极域进程（与 JiYuTrainer 相同方式，无需重启极域）。
- **Hook**：在极域进程内对窗口、进程、文件、键鼠、截屏等 API 做 inline hook，吞掉极域强制全屏、改窗口样式、黑屏肃静、结束进程等行为；子类化广播窗与渲染子窗实现窗口化 / 全屏 / 置顶及画面同步；通过共享内存和管道与 Agent 交换策略、广播窗命令与状态。
- **分离 / 卸载**：Agent 通过共享内存通知 Hook 恢复窗口过程、注销热键并卸载全部 Hook，然后用远端 `GetModuleHandleW` + `FreeLibrary` 把 DLL 真正从极域进程卸载；卸载受控端时再退出并延迟删除自身目录。
- **受控命令**：Agent 以 `cmd /c` 执行命令并回传结果；单台终端的实时回传使用流式执行——独立工作线程边读管道边以 `exec_chunk`（base64 原始字节 + OEM 代码页）推送，ClassKit 用增量解码器拼接显示。

## 从源码运行与打包

环境：Windows 10+、Python 3.9+、`customtkinter`（`pip install -r requirements.txt`）。

```powershell
python app.py
```

打包为单文件 exe（仓库根目录已有 `payload/` 与图标）：

```powershell
pip install pyinstaller
pyinstaller --noconfirm ClassKit.spec
```

产物为 `dist/ClassKit.exe`。

如修改了 ClassBuddy 源码，需要 32 位 MinGW（MSYS2 mingw32，`i686-w64-mingw32-gcc`）重新编译并更新 `payload/ClassBuddy`：

```powershell
& ".\ClassBuddy\build.ps1"
```

脚本在 `ClassBuddy\bin` 生成产物，并自动复制 `ClassBuddyAgent.exe`、`ClassBuddyHook.dll`、`CBLoader.exe` 到 `payload\ClassBuddy`。

## 文件说明

- `app.py`：ClassKit 界面与业务逻辑
- `cbnet.py`：受控端 TCP 服务（注册、心跳、状态、命令）
- `protocol.py`：极域 DMOC 报文构造
- `discovery.py`：网段解析、扫描、本机信息
- `fileserver.py`：发送文件 / 部署用的临时 HTTP 服务
- `tasks.py`：常用命令动作与受控端部署脚本
- `ClassKit.spec`：PyInstaller 打包配置
- `payload/ClassBuddy/`：打包内置的受控端三个文件
- `ClassBuddy/`：受控端源码
  - `agent/`：常驻 Agent（看护注入、TCP、流式命令、提权、自卸载）
  - `hook/`：注入极域进程的 Hook DLL（广播窗、策略拦截、窗口/进程/文件/键鼠 API Hook）
  - `loader/`：注入器 `CBLoader`
  - `shared/cbproto.h`：Agent / Hook / 共享内存公共定义
  - `build.ps1`：编译脚本
  - `LICENSE-JiYuTrainer.txt`：JiYuTrainer 的 MIT 许可

## 第三方与许可

- 本项目使用 GNU GPL v3 许可证，全文见 `LICENSE`。
- 注入与分离方式、广播窗窗口行为参考并借用了 [JiYuTrainer](https://github.com/imengyu/JiYuTrainer)（MIT，Copyright (c) 2019 Mengyu / 梦欤）的代码与思路，其许可全文见 `ClassBuddy/LICENSE-JiYuTrainer.txt`。
- 「执行命令」「发送文件」「受控命令」等能力等同于极域教师端权限，请只在获授权的环境中使用。

## 免责声明

本工具仅供学习交流和在本人管理的教学 / 实验环境中使用。使用者应自行遵守所在学校的规定及当地法律法规，因不当使用造成的一切后果由使用者承担。
