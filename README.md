# AI 桌面精灵

Windows 桌面智能助手团队项目。当前网页演示通过 Node.js 服务连接 DeepSeek C 模块和 Win32 本机工具。

## 目录说明

- `index.html` 和 `*.js`：网页界面、聊天上下文和本地 Node.js 服务。
- `app/ai/`：DeepSeek C 模块。网页和独立 C/C++ 调用接口共用同一套 WinHTTP 实现。
- `native/`：本机操作工具，独立编译。
- `easyx/`：第 2 天桌宠与第 5~6 天聊天窗口，EasyX 可视化实现，独立编译。

## 运行网页演示

1. 安装 Node.js 和 Visual Studio 的「使用 C++ 的桌面开发」组件。在 Windows 用户环境变量中设置 `DEEPSEEK_API_KEY`，然后打开新的 **x64 Native Tools Command Prompt for VS**。
2. 在仓库根目录执行下面的命令。第一个脚本编译模型调用程序，第二个脚本仅在需要本机工具时执行。

```bat
app\ai\build_web.bat
native\build.bat
node server.js
```

3. 浏览器打开 `http://127.0.0.1:3000`，在「模型设置」选择 **DeepSeek C 模块**。发送一条消息，页面会将对话交给 `server.js`，后者通过 `app/ai/deepseek_web.exe` 调用 `deepseek_client.c`。界面继续按原有方式接收流式回复。

后端模式使用 `deepseek-flash`。浏览器直连的 Base URL、模型名和 Key 设置仅用于直连模式。单独使用 C 接口或接入 EasyX 时，可参阅 [AI 模块接入说明](app/ai/接入说明.md)。本机工具说明见 [native 使用说明](native/使用说明.md)。

## 运行 EasyX 可视化版

需要另外安装 [EasyX](https://easyx.cn)，然后在 **x64 Native Tools Command Prompt for VS** 中执行：

```bat
easyx\build.bat
```

生成两个程序：

- `easyx\day02-sprite\Day2Sprite.exe`：透明置顶的人形桌宠，左键拖动、右键菜单。
- `easyx\day05-06\Day56GUI.exe`：可视化聊天窗口，读取 `easyx\day05-06\config.json` 中的模型配置，填写真实 Key 后即可联网对话；未填写时使用本地模拟回复。

桌宠右键菜单的「和小蓝聊天」会启动同目录规则下的 `Day56GUI.exe`。

## 协作规范

- 全部源码统一使用 UTF-8，文件名使用英文小写和下划线。
- 程序保留一个 `main` 入口。各成员只负责自己的业务模块，合并前共享接口约定。
- 使用团队约定的 Git 仓库和分支，不提交 API Key、本地配置、IDE 缓存或编译产物。
