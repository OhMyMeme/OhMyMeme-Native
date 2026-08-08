# OhMyMeme Native

OhMyMeme Native 是面向 Windows 10/11 x64 的原生表情包管理器。它使用 C++20 重写后端，同时保留 OhMyMeme 熟悉的界面和使用方式。

[下载最新版本](https://github.com/OhMyMeme/OhMyMeme-Native/releases/latest)

![OhMyMeme Native 主界面](docs/images/main-window.png)

## 功能

- 集中管理本地 PNG、JPEG、GIF、WebP 等表情文件
- 搜索、分组、分页、排序和最近使用
- 使用全局快捷键快速打开窗口或收藏剪贴板图片
- 复制图片到剪贴板，也可以直接拖到 QQ、微信等应用
- 只读导入 QQNT 收藏、微信收藏和 Android QQ 缓存
- 支持 FTP、WebDAV、S3 和 Cloudflare R2 同步
- 支持静态图转换、动图复制和 STG3 隐写图片还原
- 数据、缓存和配置保存在本机，QQ、微信来源始终只读

## 使用方法

1. 从 [Releases](https://github.com/OhMyMeme/OhMyMeme-Native/releases) 下载并安装。
2. 点击“导入”添加图片或文件夹，也可以将文件拖入主窗口。
3. 点击表情即可复制；需要发送文件时，将卡片直接拖到目标应用。
4. 在设置中修改快捷键、分组方式、复制处理和同步选项。
5. QQ、微信和 Android 缓存导入入口位于设置页面。

![OhMyMeme Native 设置界面](docs/images/settings-window.png)

当前发布包尚未进行 Authenticode 签名，Windows 可能显示未知发布者提示。请只从本仓库的 Releases 页面下载。

## 技术框架

```text
Win32 主窗口 / 设置窗口
        |
     WebView2
        |
Promise API Bridge + 127.0.0.1 随机端口静态服务
        |
导入与剪贴板 | SQLite 数据库 | QQ/微信/ADB | 同步与更新
                                      |
                         FTP / WebDAV / S3 / R2
```

- C++20、CMake、CTest、MSVC x64
- Win32 与 WebView2 窗口
- SQLite WAL 数据库
- libcurl 网络传输
- Windows DPAPI 凭据保护
- Inno Setup 安装包

Python 原版项目：[OhMyMeme/OhMyMeme](https://github.com/OhMyMeme/OhMyMeme)

## 许可证

本项目按照 [GPL-3.0](LICENSE) 发布。第三方组件及许可证见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
