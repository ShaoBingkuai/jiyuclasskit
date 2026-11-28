# ClassKit 课堂终端工具箱

基于极域（Mythware）学生端 DMOC 协议实现的局域网课堂工具，用于在自己管理的教室中发送通知、执行命令、开关机、打开网页、下发文件等。

- 作者：烧饼块
- 项目地址：https://github.com/ShaoBingkuai/jiyuclasskit
- 极域2019豪华版v6实测可用

> 说明：本开源版只包含「主机扫描 + 课堂指令下发」，不包含任何受控端、Hook、聊天或监控功能。

## 功能

- **主机扫描**：按网段并发 ping，自动反查主机名，按 IP 数值排序（本机置顶）
- **课堂消息**：向选中主机弹出通知窗口
- **执行命令**：通过 `cmd /c` 在目标机执行（等同于极域教师端的命令通道）
- **系统操作**：关机 / 重启 / 注销 / 锁屏（带二次确认）
- **网页与程序**：远程打开网址（可选 Edge kiosk 全屏）或本机程序
- **发送文件**：本机临时 HTTP 服务，目标机 PowerShell 下载到桌面
- **其他**：Ctrl/Shift 多选、Ctrl+滚轮缩放表格、右键菜单、日志导出

## 环境

- Windows（在 Windows 10 上开发和测试）
- Python 3.9+
- [customtkinter](https://github.com/TomSchimansky/CustomTkinter)

```bash
pip install -r requirements.txt
python app.py
```

## 打包成单文件 exe

```bash
pip install pyinstaller
pyinstaller --noconfirm --onefile -w --name ClassKit --icon icon.ico --add-data "icon.ico;." app.py
```

产物在 `dist/ClassKit.exe`，可直接拷贝到其他机器运行。`--icon` 设置 exe 图标，`--add-data` 把图标打进包内供窗口使用。

## 使用

1. 启动后会自动填入本机网段，点「扫描」。
2. 在左侧表格中用 Ctrl / Shift 多选目标主机（橙色「本机」行会跳过控制类操作）。
3. 在右侧选择功能页；端口默认 `4705`（极域学生端默认端口）。
4. 操作结果和报文大小会输出到底部日志，可点「导出」保存。

## 长度限制

DMOC 是单包 UDP，超过约 1400 字节会被分片或截断，因此界面做了校验：

| 项目 | 上限 |
| --- | --- |
| 执行命令 | 410 字符 |
| 课堂消息 | 671 字符 |

超限时会在发送前弹窗提示，不会静默失败。

## 协议说明

`protocol.py` 头部注释记录了 DMOC 报文的完整布局（头 40 字节 + 命令体），包括命令码 5（消息）、15（执行命令）、`0x10000013`（重启）、`0x10000014`（关机）。

报文结构来自对学生端 `StudentMain.exe` / `LibBaseTrans.dll`（1.09.0.000）的静态分析，未使用任何第三方抓包数据或代码。

## 免责声明

本工具仅用于自己管理的教学/实验环境。请遵守所在学校的规定以及当地法律法规，不要用于未经授权的设备或网络。
