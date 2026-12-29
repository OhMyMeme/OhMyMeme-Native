# OhMyMeme Native

> **Native 版已停止维护。** 本仓库保留最后的开发源码，供 [OhMyMeme Python 版](https://github.com/OhMyMeme/OhMyMeme) 开发者参考。源码包含未完成实机验收的功能，不代表已发布的安装包。

OhMyMeme Native 是面向 Windows 10/11 x64 的原生表情包管理器。它使用 C++20 重写后端，同时保留 OhMyMeme 熟悉的界面和使用方式。

## 给 Python 版开发者的源码导航

- 分组与排序：[数据接口](src/data_api.cpp)、[SQLite 查询](src/database.cpp)。Native 的分组 ID `-4` 和 `-5` 分别表示普通表情和动图，移植时请按含义映射。
- 复制与拖放：[剪贴板格式](src/clipboard_output.cpp)、[窗口外拖放](src/external_drag.cpp)。
- 本地智能推荐：[输入识别](src/text_observer.cpp)、[分阶段索引构建](src/main.cpp)、[索引切换](src/embedding_index.cpp)、[候选排序](src/recommendation_service.cpp)。对应的行为用例见 [tests](tests/)。

![OhMyMeme Native 主界面](docs/images/main-window.png)

## 功能

- 集中管理本地 PNG、JPEG、GIF、WebP 等表情文件
- 搜索、分组、分页、排序和最近使用
- 使用全局快捷键快速打开窗口或收藏剪贴板图片
- 复制图片到剪贴板，也可以直接拖到 QQ、微信等应用
- 可选的 QQ/微信智能表情推荐：仅聊天消息输入框中的常见短语或疑问、惊讶、无语等标点意图会在停顿约 300ms 后触发；候选条自动跟随 Windows 明暗主题，最多准备 18 项并支持无闪烁拖动、滚轮和右箭头浏览，点击只粘贴、不自动发送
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
6. 如需智能推荐，请先手动关闭 QQ 或微信自带的表情推荐，再在设置中确认并启用；首次启用会后台下载并校验本地图文模型。中文输入法提交短语时，推荐会在提交后继续识别，不读取或上传聊天正文。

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
- ONNX Runtime CPU 图文语义推理，模型首次启用时单独下载
- Windows DPAPI 凭据保护
- Inno Setup 安装包

Python 原版项目：[OhMyMeme/OhMyMeme](https://github.com/OhMyMeme/OhMyMeme)

## 许可证

本项目按照 [GPL-3.0](LICENSE) 发布。第三方组件及许可证见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 动态智能推荐

- 本地多模态索引会组合 PP-OCR 文字、SigLIP2 画面语义、按需 Qwen3-VL 复杂图理解和 BGE-M3 语义融合，生成当前表情库专属的动态关键词与语境索引；没有达到相关性门槛的词不会触发候选。
- 输入检测由 QQ/微信前台与焦点事件唤醒，并优先订阅活动聊天编辑器的 UI Automation 文本变化事件；仅在该编辑器活动时运行低频恢复看门狗。离开 QQ/微信后不持续读取 UIA 文本。
- 人工覆盖、动态词典、默认网络词典、语义词典和本地文本向量候选会进入同一排序流程；词典命中不会阻断高相关语义候选，语义模型不可用时仍保留本地词典和人工结果。
- 设置页提供保守、均衡、积极三档触发策略，仅调整动态词条的最低置信度；固定聊天意图和明确标点不受影响。收藏、最近使用和个人偏好不能把低相关候选抬入结果。
- 只有点击候选、剪贴板写入成功并完成 Ctrl+V 粘贴后，才记录本地正反馈。该反馈在 QQ、微信和全部本地表情之间共享，不上传聊天文字或图片。
- 导入、同步、删除或手动重建后会后台批量更新索引。完整构建按“感知提取（PP-OCRv6 + SigLIP2）→复杂图理解（按需 Qwen3-VL）→语义融合（BGE-M3）”分阶段运行，阶段切换时释放上一阶段的重型会话，降低峰值提交量和显存占用。
- 设置页会分别显示模型下载/校验进度、总完成数、阶段内进度、Qwen 必需/完成数和系统提交空间/显存余量；资源不足时构建进入可取消的等待状态并持续心跳，可手动要求立即重新检查资源。
- 设置页运行诊断在原有九项进程内计数之外，区分无目标、无文本事件、未触发、召回空、过滤空、展示失败、已展示和插入失败，并显示已展示/触发的分母与成功率；计数不持久化，也不采集或显示聊天正文。
- 动态词库暂时缺少某个词时，仍会使用系统保底短语识别常见表达（例如“谢谢”），不会因为动态索引不完整而完全不触发。
- OCR、视觉编码、复杂图理解和语义融合均为本机离线构建。安装包携带固定模型合同，首次启用时按需下载并逐文件校验；索引发布后会卸载 PP-OCR、SigLIP2、Qwen3-VL 和 BGE-M3 推理会话，日常推荐只保留数据库、内存词典、事件监听和按需轻量文本模型。

### 智能推荐 2.0 构建边界

- 索引重建使用独立的 `suggestion-index-<build-id>.db` 候选文件；构建、取消或失败期间继续使用旧的 active 索引，只有多模态版本发布成功后才切换文件元数据。
- 停止下载/停止构建会贯穿模型队列、多模态 staging 和发布前检查；未发布候选文件会清理，已发布索引不会被回滚覆盖。
- 构建负载按电池、前台全屏和系统负载自适应，设置页显示高性能、平衡或暂停状态。
- 生产索引使用 PP-OCR、SigLIP2、Qwen3-VL 和 BGE-M3 的真实本地 provider。OCR、SigLIP2 和 BGE-M3 保留 CUDA 优先及可用时的 CPU/DirectML 回退；已校验的 Qwen3-VL INT4 合同固定使用 CUDA，不静默切换到未经验证的 provider。
- Qwen 仍只处理 OCR/视觉低置信度或语义冲突的项目，但所有 `requires_vlm=true` 项都必须成功完成。`vlm_resource_exhausted` 会释放 Qwen 会话并等待资源后重试，不能转换成成功结果、跳过 Qwen 或发布缺少 Qwen 语义的候选索引。
- 多模态模型由本地 `suggestion-model/model-assets.json` 注册表提供固定 model id、revision、HTTPS 来源、SHA-256、许可证、量化方式、输入输出节点、执行 provider 和文件尺寸。注册表覆盖 OCR、视觉、VLM、融合和运行期文本五个角色，声明总包控制在 3–6GB；应用逐文件校验实际尺寸和 SHA-256，失败或中断时保留旧活动索引。
- 模型合同或流水线版本变化时，发布前读取本地 `suggestion-quality-set.json` 授权数据集，对 active 与 candidate 分别计算 Recall@5、MRR 和空意图误触发率；数据集缺失、指标未达最低值或新版本未显著提升时保留旧 active 索引。同合同的新增、替换、删除增量不重复要求质量集。
- 候选数据库保存感知、视觉向量、Qwen 结果、完成阶段和构建资源状态；发布前硬性验证所有必需 Qwen 项以及四命名空间完整性。失败或取消只终止候选，上一份活动索引继续可用。索引构建完成后释放重型推理 session；词典未命中而需要本地文本向量检索时按需重新加载，空闲 30 秒后再次释放。
- ONNX Runtime 会按 CUDA、DirectML、CPU 顺序尝试真实可用的执行提供程序；当前随 Native 发布的 runtime 是 CPU-only 时，设置页会如实显示 CPU，不把 provider 名称当成 GPU 已启用。
- 默认词典更新器只接受带固定公钥、SHA-256 和 Ed25519 签名的更高版本包，使用 `.part` 临时文件和 Windows 原子替换；没有配置官方 URL/生产公钥时保持 `not_configured`，不会下载或替换内置词典。
- 本地候选词池同时覆盖网络聊天表达，例如“谢啦、蟹蟹、辛苦啦、笑不活了、绷不住了、贴贴、破防了、好耶、芜湖、妥了、达咩、我真的会谢”等；这些词仍需通过当前表情库的图文相关性筛选后才会进入动态索引。
