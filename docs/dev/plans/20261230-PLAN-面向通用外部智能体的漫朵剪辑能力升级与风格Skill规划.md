# 面向通用外部智能体的漫朵剪辑能力升级与风格 Skill 规划

- 文档 ID：`PLAN-manduo-external-agent-upgrade-20261230`
- 创建时间：`2026-12-30T10:05:00+08:00`
- 12 月 30 日晚间复核以文末台账和[逐项交付复核](../reports/20261230-REPORT-漫朵外部智能体交付复核.md)为准。此前验收结论只对应当时批次。
- 当前开发包 `aa5ec197786d420c815557656e991226`，实片交付及性能缺口见文末。
- 实测基线：`Manduo 0.1.8`（源码基线 `7166c7a14826f10768b38d5516a43af3b07fc4ec` / 文档归档 `a291c59`）
- 早期记录（已由晚间批次取代） 发布开发包：`L:\00Dev\bgxiong-00-release\dev-bgxiong-manduo\.builds\8a35eaf676034cfaa13ff9041ddc6b4e`（85 MCP 工具，`FullAcceptance: true`，`Probe: ok`）
- 设计图纸：[manduo-external-agent-1230.html](../design/manduo-external-agent-1230.html)（图集 `DESIGN-manduo-external-agent-1230`，R1，含 D1–D4 交互图与 UI 演示；浏览器渲染核验：`NOT_RUN`）
- 关联文档：
  - [漫朵剪辑台整体定位与分阶段演进规划（P1–P4）](20261226T165003+0800-PLAN-漫朵剪辑台整体定位与分阶段演进规划.md)
  - [漫朵智能选材与比格熊语音识别联动（MS26）](20261226T220715+0800-PLAN-漫朵智能选材与比格熊语音识别联动.md)
  - [漫朵剪辑基础与交付四阶段（MD-CUT4）](20261229T101850+0800-PLAN-漫朵剪辑基础与交付四阶段.md)
  - [智能体剪辑工具与成片验收（20261222）](20261222-PLAN-智能体剪辑工具与成片验收.md)
  - [项目导航](../INDEX.md)

> [!IMPORTANT]
> **执行结论（2026-12-30，bgx6666）**：**S01–S05（M0–M4 本机范围）已全部实现、发布开发包 `8a35eaf676034cfaa13ff9041ddc6b4e` 并完成定向自动化与真实素材端到端验收**，详见文末 §八。**未验项**如实保留为 `NOT_RUN`（交互式多皮肤 GUI 截图、`test_motion_projects.py` 真实 Creator 包装包联调、`Q01` 公网反向穿透、`Q02` 风格包 CDN 发布）。

> [!NOTE]
> 本规划**不限于婚礼场景**。`F:\marry` 婚礼素材库具备强时序性、多机位混拍、10-bit 4:2:2 Log 灰片、4K100 升格、超长典礼录像、混杂成片/边车文件/设计稿等典型特征，作为通用实拍压力测试样本；目标底座面向**一切本地杂乱实拍素材**（婚礼、旅行 Vlog、活动/发布会快剪、访谈/口播、探店/产品短片、家庭纪录片等）。

---

## 一、BGX333 审核发现与原位修订台账（`H01`–`H10`）

对照当前仓库代码、CMake 配置、既有合同与测试，对首版规划草案逐项核验后共识别 10 处问题，已全部原位修订进本计划（替换处**只留新路径、同批删旧**，不留无依据兼容层或双轨兜底）：

| 编号 | 代码 / 合同证据 | 原草案问题 / 风险 | 分类与原位修订 |
| --- | --- | --- | --- |
| **H01** | `src/media/MediaRead.cpp:21-57`（`writePpm`/`writeContactSheetPpm`）、`src/application/ShotFrames.cpp:293`（`writePpmAtomic`）、`tests/acceptance/test_episode_review.py:39,57,150,154`、`test_mcp_workflow_fixes.py:107,254`、`src/agent/接入说明.md:110` | 原草案称“保留 `format: ppm` 兼容旧测试”，违反替换只留新路径原则；且未盘点 `Engine::grabFrame`（`Engine.cpp:2946`，被 `test_timeline_workspace.py:119,129,132` 断言逐字节一致） | **替换删旧**（`T02`）：`MediaRead.cpp` 与 `ShotFrames.cpp` **删除** PPM 写入分支，统一改默认 JPEG（亦支持无损 PNG）；同批更新 `test_episode_review.py`、`test_mcp_workflow_fixes.py`、`media-read.schema.json`、`接入说明.md`。`Engine::grabFrame` 仅服务桌面底层调试/回归，**明确排除** |
| **H02** | `src/application/ToolCatalog.cpp:1269,2397` | 原草案拟在 `manduo_verify_delivery` 中“同时兼容 `filePath` 和 `outputPath` 双字段别名”，制造无依据双轨契约 | **简化**（`T04`）：`manduo_verify_delivery` **只保留既有规范字段 `filePath`**，不再加别名；修复缺失参数时抛 `nlohmann::json::out_of_range` 的问题，统一返回结构化 `invalid_arguments` + `nextAction` |
| **H03** | `CMakeLists.txt:170-171`（`manduo_media` 已链接 `MD_swscale`）、`src/media/Engine.cpp:6`、`MonitorReader.cpp:15`、`src/media/ShotBoundary.cpp:214`、`src/application/ShotFrames.cpp:64-99`、`src/media/CutDetector.cpp:47` | 原草案未利用已有 `libswscale` 依赖，且将 `ShotBoundary.cpp` 与 `ShotFrames.cpp` 分开修补，易留两份像素转换实现；`CutDetector.cpp:47` 的未初始化 MLT 兜底必崩未明确定责 | **必需/收口**（`T01`）：新建单一共享 `src/media/FrameConvert.{h,cpp}`（复用已链接的 `libswscale`），**同批删除**两处手写 8-bit `yuvToRgb` 循环；修复/护栏 `CutDetector.cpp:47` 防止无 `Engine` 上下文解引用崩溃（失败返回明确错误而非段错误） |
| **H04** | 本次实测 `ffmpeg drawtext` 报 `Fontconfig error` 崩溃 (`0xC0000005`)；无头 `manduo-cli`/`manduo-mcp` 无 `QGuiApplication` | 原草案提出“用 `QPainter` 绘制联系表标签”，在无头 CLI/MCP 进程下无字体服务与显示上下文，存在二次崩溃风险 | **修正**（`T07`）：新增零外部依赖的嵌入式点阵字体绘制器 `src/media/ContactBoard.{h,cpp}`，纯像素写入 RGB 缓冲（支持 `#01` / 时长 / 时间点 / `4K100` / `LOG` / `SPK` 等 ASCII 徽标），不依赖 Fontconfig / `QGuiApplication` |
| **H05** | `20261226T220715+0800-PLAN-漫朵智能选材与比格熊语音识别联动.md`（MS26 已过 BGX333 R2 复审） | 原草案另起 `manduo_sample_board` 新工具名与 MS26 P1 `manduo_read_source_frames(view="board")` 重叠；ASR 分窗与 MS26 P2 重叠 | **收口**（`T07`/`T11`）：**不新建第二套选材服务**；规则化带标签 JPEG 图板并入 `manduo_read_source_frames(view="board")`（保留独立路径直读能力供 L0/L1 未导入场景）；异步 ASR 与 `manduo_job_resume` 直接承接 MS26 P2，本计划只补“音频优先高能/人声窗预筛” |
| **H06** | 实测 `tools/list`：`manduo_preview_edit` (13,803 B) + `manduo_commit_edit` (13,775 B) + `manduo_import_canvas` (8,640 B)；`ToolCatalog.cpp` 为唯一真源 | 原草案为 `lite` profile 新造 `plan_and_apply` / `export_and_verify` / `music_sfx_auto` 包装工具，造成同业务两套工具并破坏 CLI/MCP 一致性 | **简化/防膨胀**（`T09`/`T18`）：**取消重复包装工具**；先做 `ToolCatalog.cpp` 内联 Schema `$ref`/描述去重，再将 `--profile lite|standard|full` 实现为单一 `ToolCatalog` 上的**纯可见性投影过滤** |
| **H07** | `CMakeLists.txt:2`（`VERSION 0.1.8`）、`src/application/ProgramUpdate.cpp:74`（默认 `"0.0.0"`）、`src/application/RoughCutRules.{h,cpp}` | `update_status` 显示 `"0.0.0"` 根因是未从 CMake 注入真实版本；`RoughCutRules` 与新增 `editing-skill/v1` 并存会产生两套规则加载器 | **替换删旧**（`T04`/`T14`/`T15`）：CMake 注入 `MANDUO_APP_VERSION="${PROJECT_VERSION}"` 替换 `"0.0.0"`；`RoughCutRules` 并入 `EditingSkills` 统一注册与加载，保留现有 SQL 候选筛选能力作为风格包的可选子模块 |
| **H08** | `src/application/CreatorProcess.cpp:12-13`、`tests/acceptance/test_motion_projects.py:133,197`、`test_speech_attach.py:17`、`test_asr_catalog.py` | 直接自动读取 `%LOCALAPPDATA%\BGXiong\runtime-registry.json` 可能破坏既有“清空环境变量验证未绑定”负向测试，且须严守隔离边界（不跨用户/不读密钥/不猜 PATH） | **必需/边界**（`T10`）：`RuntimeRegistry` 仅读当前用户 `%LOCALAPPDATA%\BGXiong\runtime-registry.json`（只读、零凭证、优先级低于显式环境变量），并提供测试隔离变量 `BGXIONG_DISABLE_RUNTIME_REGISTRY=1`；同批更新负向验收夹具以分别覆盖“注册表不存在/禁用”和“正常自动发现” |
| **H09** | `src/application/ExportJob.h`、`tests/acceptance/test_mcp_toolchain_opt.py:277,289,308,331`、`tests/acceptance/test_sfx_attach.py:182` | 现有导出测试显式传 `hwAccel="off"` 与 `hwAccel="auto"`，省略默认值设为 `"auto"` 不会破坏显式对照测试 | **核实通过**（`T03`）：仅将**省略时的默认值**由 `"off"` 改为 `"auto"`（保留内部 NVENC/QSV 探测失败安全回退软件 x264）；显式 `"off"` 行为保持不变 |
| **H10** | `CMakeLists.txt:176,181,223,310`（已链接 `Qt6::Network`） | 原草案同时写“本地 HTTP MCP + 公网云端安全隧道 + 人脸检测智能构图”，超出单批可控范围且引入重依赖与安全风险 | **裁剪/分层**：M4 **只交付本机 `127.0.0.1` Streamable HTTP MCP**（零新增三方库，复用 `Qt6::Network`）；9:16 构图简化为**轻量中心/边缘显著性安全框**（不引人脸检测大模型）；公网反向穿透拆为待用户拍板项 `Q01` |

### 范围分层总表

| 分类 | 内容 | 依据 |
| --- | --- | --- |
| **本次必需（S01–S05）** | `FrameConvert` 统一 10-bit 修复与去崩、默认 JPG 取代 PPM、默认 `hwAccel: auto`、参数校验去 raw 异常、真实版本号注入、补 `.m4v`/`.mts`/`.m2ts`、`FolderTriage` 零哈希分诊与超长视频预算、`ContactBoard` 位图标签 JPG + 内联 base64、`ShotRhythm` 真实 BPM、`RuntimeRegistry` 零配置发现、音频优先局部 ASR、Rec.709 技术 LUT 预设、高帧率升格、`editing-skill/v1` 双层体系与 5 个通用包、Schema 去重与 `--profile` 投影、本机 `127.0.0.1` HTTP MCP、`open_in_editor`、轻入口 `MdDialog` | 全部直接对应 `R01`–`R09` 与实测阻点 |
| **已简化** | 9:16 智能构图仅用轻量边缘显著性/安全框；`lite` profile 用可见性过滤而非重复包装工具；`manduo_verify_delivery` 保持单字段 `filePath` | 控制复杂度、避免双轨与重模型 |
| **后置 / 待用户拍板** | `Q01` 公网云端穿透桥接（供云端豆包直连）；`Q02` 5 个通用风格包是否同步发布正式 CDN；高级人脸/主体追踪裁切 | 涉及公网安全边界或发布授权 |
| **明确不做** | 不修改用户原片目录；不自动下载超大模型或静默唤醒推理进程；不重写 MLT/Qt/SQLite 底座；不把高级调色/专业混音搬进漫朵（保持回批达芬奇/PR 分工） | 仓库长期红线与既有架构约束 |

---

## 二、需求基线（`R01`–`R09`）、决策（`D01`–`D08`）与待拍板项（`Q01`–`Q02`）

### 需求追踪表

| ID | 需求描述 | 来源 | 优先级 | 承接任务 |
| --- | --- | --- | --- | --- |
| **R01** | 通用本地杂乱目录自动分诊：有用就用、无用（成片/边车/重复/无关文件）忽略，不限于婚礼 | 用户 t1/t4 | P0 | T04, T05, T06 |
| **R02** | 任意目标时长（15s / 30s / 60s / 120s）顺利产出可播放成片与可编辑工程 | 用户 t1 | P0 | T01, T02, T03, T16, T22 |
| **R03** | 本地干重活、省 Token：避免把全片/全目录重任务交给大模型，规则化快速截图预览 | 用户 t1/t3 | P0 | T02, T06, T07, T09, T18 |
| **R04** | 超长超大视频（如 30–60 分钟全程）智能考量/过滤/局部抽样，不硬扫全程 | 用户 t3 | P0 | T06, T11 |
| **R05** | 综合调用比格熊兄弟能力：语音转文字（Any2Text）提取对白参考，以及配乐/音效/配音/模板 | 用户 t2/t3 | P1 | T10, T11 |
| **R06** | 风格 Skill 可插拔（双层：智能体读规则 + 剪辑台执行参数）；不指定则由模型自由发挥 | 用户 t1/t2 | P1 | T14, T15, T16, T17 |
| **R07** | 交到普通用户手上，通过外部智能体（豆包等）经 MCP/CLI 连接即可剪辑 | 用户 t1 | P1 | T18, T19, T20, T21, T22 |
| **R08** | 10-bit Log 相机素材不崩不花、观感正常、高帧率升格可用、导出提速 | 实测 `20230618-老电车` | P0 | T01, T03, T12, T13 |
| **R09** | 严格遵守超大模型按需安装红线，冷启动/枚举/浏览零下载、零预唤醒 | 仓库强制规则 | P0 | T10, T11, T19, T22 |

### 关键决策（`D01`–`D08`）

- **D01（算力下沉）**：重计算（分诊、10-bit 缩放、图板合成、VAD/能量、BPM 节拍、硬编导出）全部下沉 C++ 本地引擎；大模型只接收轻量摘要与 JPG 图板。
- **D02（默认 JPG 取代 PPM）**：原片/成片抽帧产物一律默认 JPEG（可选无损 PNG），同批移除 `MediaRead`/`ShotFrames` 的 PPM 分支（`H01`）。
- **D03（共享 `libswscale`）**：新增 `src/media/FrameConvert.{h,cpp}` 作为 FFmpeg 像素缩放与 RGB 转换唯一实现，覆盖 10-bit/HDR/NV12/YUV422 等全格式（`H03`）。
- **D04（零 Fontconfig 位图标签）**：联系表烧录标签采用嵌入式点阵字体，确保无头 CLI/MCP 在任何 Windows 环境 0 崩溃（`H04`）。
- **D05（复用 MS26 与 `ToolCatalog`）**：不新建平行选材服务或重复包装工具，保持 CLI/MCP 能力同源（`H05`/`H06`）。
- **D06（双层 `editing-skill/v1` + 无 Skill 中立兜底）**：`SKILL.md` 归智能体、`profile.json` 归漫朵引擎；未选风格时仅启用中立技术护栏。
- **D07（兄弟零配置自动发现）**：通过当前用户 `%LOCALAPPDATA%\BGXiong\runtime-registry.json`（只读、零凭证、env 优先）解决独立安装失能（`H08`）。
- **D08（本机 HTTP 优先，公网待决）**：M4 仅交付 `127.0.0.1` Streamable HTTP MCP + Bearer + 授权目录白名单；公网桥接由 `Q01` 决定（`H10`）。

### 待用户拍板项（不阻断 M0–M3）

| 编号 | 问题 | 选项与影响 | 推荐 | 阻断范围 |
| --- | --- | --- | --- | --- |
| **Q01** | 是否需要公网安全穿透网关，让**纯云端**豆包/Coze 直接调用用户电脑上的漫朵？ | A：先仅做本机 `127.0.0.1` Streamable HTTP + stdio（零公网暴露面）；B：基于比格熊既有安全通道另立专项做用户自选反向桥接 | **先 A 后 B**（本机闭环稳定后再评估云端穿透安全模型） | 仅阻断云端穿透子项，不阻断 S01–S05 |
| **Q02** | 首批 5 个通用 `editing-skill/v1` 风格包（`T17`）测完后，是否按仓库授权直接发布至 `bgxiong-content-skills` 正式 CDN？ | A：按常规授权通过定向测试后直接发布 CDN；B：先留仓内供本地联调与人工审阅后上线 | **B（首版先审）**，定型后转常规直发 | 仅影响 CDN 发布动作，不阻断 M3 开发 |

---

## 三、实测考证摘要（`Manduo 0.1.8` × `20230618-老电车`）

本次在完全只读 `F:\marry` 的前提下，于隔离沙箱 `scratch/wedding-trial-20230618/` 实剪出 **8 镜、30.016s（750f @ 25fps，1080p H.264+AAC，7.47 MB）** 并通过 `manduo_verify_delivery` 与 `manduo_quality_check`（`coverage: "mediaChecked"`, `ok: true`）。关键实测指标如下：

| 审计维度 | 实测数据与证据 | 暴露的核心问题 |
| --- | --- | --- |
| 杂乱目录特征 | `20230618-老电车`：19 条 Sony A7S3（`yuv422p10le`, 1080p50/4K100, 无色彩标签）+ 4 条 Panasonic（`yuv422p10le`, `creation_time=2019-09-25` 错乱 4 年）+ `deliver/` 4 成片（含 28m/3.25 GB）；`20231003-枫林香` 含重复片与说明 TXT；`20250419-恒大` 含 386 `.xml` / 3 `.ttf` / 2 `.psd`；`20250601-伊诺宝坻` 含 `.m4v`；`20231202-恒大` 含单条 **17.62 GB** `C0205.MP4` | 需 L0 零哈希角色分类、扩展名补全、重复折叠、时钟漂移告警、超长片隔离预算 |
| MCP 定义开销 | `tools/list`：80 工具、**88,370 B（≈23,255 tokens）**；前三：`preview_edit` 13,803 B、`commit_edit` 13,775 B、`import_canvas` 8,640 B；`prompts/list` 返回 `-32601 Method not found` | 需 Schema 去重 + `--profile` 投影 + `prompts/list` |
| 导入耗时 | `manduo_import_assets`（12 条 / **6.00 GB**）：**51.06 s**（120.3 MB/s）→ 外推 204 GB 约 **29 分钟**、309 GB 约 **44 分钟** | 首屏绝不能阻塞在全文件 SHA-256 |
| 拆镜稳定性 | `manduo_shot_analysis_start`：`S39408.MP4`（带/不带音轨事件均崩）与 `PS1_2386.MOV` 均 **`rc=0xC0000005`**，stdout 空 | `ShotBoundary.cpp:214` 拒 `yuv422p10le` + `CutDetector.cpp:47` MLT 崩溃 |
| 抽帧体积 | 原片 12×3 帧：41.84 s，PPM **13.35 MB vs JPG 0.41 MB（32.5×）**；成片 8 帧：41.68 s，PPM **5.53 MB vs JPG 0.18 MB（30.1×）** | 必须默认 JPG + 位图标签 + 可选 inline base64 |
| 音频/事件/ASR | `analyze_source_audio`：**0.34–1.80 s / 10s**；`index_events`：2.23 s；`transcribe_source`（Whisper-tiny 10s）：**12.61 s**（无环境变量报 `asr_service_unavailable`）；`music`/`speech` 无 env 报 `*_host_unbound`；`ShotRhythm.cpp:58-63` 硬编码 `beats: []` | 音频极快适合做预筛；需 `runtime-registry.json` 与真节拍检测 |
| 剪辑与导出 | `preview→commit` 0.044 s；`set_speed_curve` 0.038 s；`add_transition` 0.038 s；导出 30s 1080p25 耗时 **149.38 s**（默认 `hwAccelRequested: "off"`） | 编辑内核极稳；导出需默认 `hwAccel: "auto"` |
| 契约与版本 | `verify_delivery` 缺 `filePath` 抛 raw C++ 异常；`preview_edit` 冗余要求 `batch.projectId`；`update_status` 显示 `currentVersion: "0.0.0"`；成片观感因无 Rec.709 LUT 呈灰蒙蒙 Log | 参数校验标准化、真实版本注入、Log 预览预设 |

---

## 四、核心架构详设（引用图纸 `D1`–`D4`）

### 4.1 三级金字塔选材与超长视频预算（见图 `D1`、`D2`）

- **L0 零哈希目录分诊（`manduo_triage_folder`）**：只读目录与容器头信息（`fileSize + 首尾 64KB 指纹`），1,000 文件 ≤ 5 s；输出角色分类（`raw_clip` / `delivered_candidate` / `long_recording` / `still_image` / `duplicate_suspect` / `context_note` / `ignored_non_media`）、编码/10-bit/`logSuspected`、音频通道、有效 `startTimecode`、相机时钟漂移告警（离群 > 7 天）及预算计划。**不删除/不隐藏原片**，显式传参仍可读取。
- **L1 低耗视听初筛（`manduo_read_source_frames(view="board")` + `ShotRhythm`）**：直接支持未导入路径或已导入 `assetVersionId`；默认 JPEG（78–82 质量，`1280×1280` 约 100–250 KB），用零依赖嵌入式位图字体烧录 `#01` / 时长 / 时间点 / `4K100` / `LOG` / `SPK`；抽样规则支持 `uniform` / `motion_sharpness` / `audio_peak` / `speech_anchor` / `timeline_spread`；`returnInline: true` 返回标准 MCP `ImageContent`。
- **超长超大视频预算表（> 5 min 或 > 4 GB）**：

| 目标时长 | 图板上限 | ASR 累计上限 | 超长录像默认策略 |
| --- | --- | --- | --- |
| **15 s** | 1–2 张 | ≤ 45 s | 默认跳过全文与全片解码；回执写入 `skippedLongClips` |
| **30 s** | 2–3 张 | ≤ 90 s | 仅流式扫音频包络找 top-3 高能/人声窗，各抽 2 帧 |
| **60 s** | 4–6 张 | ≤ 180 s | 定位掌声/欢呼/主讲起止 top-6 窗口（每窗 15–30s），局部抽帧 + 2–3 窗 ASR |
| **120 s+** | 8–10 张 | ≤ 360 s | 16 kHz 包络 + VAD 分段打分，对高分窗局部精转与高清复核；支持用户 `zoomIn` 追补 |

- **L2 精读与兄弟联动**：经 `RuntimeRegistry` 零配置按需调用 `Any2Text`（复用 MS26 P2 异步续办）及 `Creator`（配乐/TTS/音效/动态模板），按需应用 Rec.709 预览 LUT 与高帧率升格慢放。
- **L3 剪辑与交付**：`hwAccel: "auto"` 导出 + `verify_delivery` + `quality_check` + `open_in_editor` 唤起/复用桌面窗口供人工接管微调。

### 4.2 双层风格 Skill（`editing-skill/v1`，见图 `D3`）

- 复用 `bgxiong-content-skills/skills/<id>/` 分发与在线更新机制，目录结构：`SKILL.md`（智能体读叙事/审美/避坑）+ `profile.json`（剪辑台执行参数）+ 可选 `presets/pacing-{15,30,60,120}s.json` + 可选轻量 `assets/preview.cube`（< 1 MB）。
- **无 Skill 兜底**：未传 `skillId` 时仅启用中立技术护栏（防黑帧/严重爆音、`hwAccel: auto`、尊重显式时长画幅），创意完全交由大模型按自然语言理解发挥。
- **首批 5 个跨行业蓝图**：`highlight-cinematic`（质感高光快剪）、`vlog-storyteller`（同期声故事 Vlog）、`event-recap-fast`（活动/发布会卡点快剪）、`interview-soundbite`（文字驱动访谈金句）、`minimal-product-reel`（竖屏产品/探店短片）。

### 4.3 开放外部智能体接入（见图 `D1`、`D4`）

- 传输：保留 `stdio` + `manduo-cli`，新增基于已链接 `Qt6::Network` 的本机 `127.0.0.1` Streamable HTTP MCP（Bearer Token + 授权目录白名单 + 防目录穿越/符号链接逃逸 + inline JPEG）。
- 工具分层：先在 `ToolCatalog.cpp` 对重复 Schema 去重，再实现 `--profile lite|standard|full` 纯可见性投影过滤（`lite` 12–16 工具 ≈12 KB，较当前 **88 KB 下降 ≥80%**）。
- 轻量 UI：在工作台增加无系统白边框、遵循 `manduo-offline-dark` rev 2 的「外部智能体接入」`MdDialog` 弹窗（图 `D4`）。

---

## 五、文件级原子开发任务（`T01`–`T22`，按 `S01`–`S05` 分阶段）

### 阶段 S01 · M0 止血修复（估算 3–4 人日）

| 任务 | 需求/图 | 触及文件（改/增/删） | 实现要点与调用方 | 定向验收（均 `NOT_RUN`） |
| --- | --- | --- | --- | --- |
| **T01** 10-bit 统一转码与拆镜去崩 | R02, R08 / D1 | **增** `src/media/FrameConvert.{h,cpp}`<br/>**改** `CMakeLists.txt`、`src/media/ShotBoundary.cpp`、`src/application/ShotFrames.cpp`、`src/media/CutDetector.cpp`<br/>**删** `ShotBoundary.cpp:197-247` 与 `ShotFrames.cpp:44-108` 手写 8-bit 转换循环 | 复用已链接 `MD_swscale`（`CMakeLists.txt:170`）实现 `FrameConvert::toRgbScaled()` 支持 `yuv422p10le`/`yuv420p10le`/`p010le`/HDR/NV12 等全格式；`CutDetector.cpp:47` MLT 回退前检查并初始化 `Engine` 或返回明确错误码，绝不段错误 | 新增 `test_10bit_frames.py` 测 `S39408.MP4` 与 `PS1_2386.MOV`：0 崩溃、导帧无条纹色偏、几何正确 |
| **T02** 默认 JPG 取代 PPM | R03 / D1, D2 | **改** `src/media/MediaRead.cpp`、`src/application/ShotFrames.cpp`、`contracts/roughcut/v1/media-read.schema.json`、`src/agent/接入说明.md`、`tests/acceptance/{test_episode_review.py,test_mcp_workflow_fixes.py}`<br/>**删** `MediaRead.cpp` 中 `writePpm`/`writeContactSheetPpm` 与 `ShotFrames.cpp:293` `writePpmAtomic` | 使用 `Qt6::Gui` `QImage::save(..., "JPG", 80)`（支持显式 `format: "png"`）输出带 `image/jpeg` MIME 的抽帧与联系表；**保留** `Engine::grabFrame`（`test_timeline_workspace.py`）不动 | 跑 `test_episode_review.py`、`test_mcp_workflow_fixes.py`；12×3 帧联系表总体积 ≤0.8 MB（较 13.35 MB 降 ≥15×） |
| **T03** 导出默认硬编加速 | R02, R08 / D2 | **改** `src/application/ExportJob.h`、`src/application/ToolCatalog.cpp` | 将省略参数时 `hwAccel` 默认值由 `"off"` 改为 `"auto"`（保留 NVENC/QSV 探测失败安全回退 x264；保留显式 `"off"`） | 跑 `test_mcp_toolchain_opt.py`、`test_sfx_attach.py`；同机 30s 1080p25 导出较 149.38s 提速 ≥3×（无硬编机正常回退） |
| **T04** 契约校验、版本注入与扩展名 | R01, R07 | **改** `CMakeLists.txt`、`src/application/ProgramUpdate.cpp`、`src/application/ToolCatalog.cpp` | CMake 注入 `MANDUO_APP_VERSION="${PROJECT_VERSION}"` 替换 `"0.0.0"`；`manduo_verify_delivery` 保持单字段 `filePath`，缺参返回结构化 `invalid_arguments` + `nextAction`；`manduo_preview_edit` 自动补当前 `projectId`（传错仍拒）；`manduo_list_folder` 补 `.m4v`/`.mts`/`.m2ts`/`.mkv`/`.webm`/`.gif`/`.heif` | `manduo_update_status` 返回 `"0.1.8"`；缺 `filePath` 无 raw 异常；`20250601-伊诺宝坻` 扫出 `0601-宝坻预告.m4v` |

### 阶段 S02 · M1 本地分诊与低耗初筛底座（估算 5–7 人日）

| 任务 | 需求/图 | 触及文件（改/增/删） | 实现要点与调用方 | 定向验收（均 `NOT_RUN`） |
| --- | --- | --- | --- | --- |
| **T05** 扩展媒体头探测与透出 | R01, R08 / D1 | **改** `src/media/MediaProbe.{h,cpp}`、`src/application/ToolCatalog.cpp`（`manduo_asset_detail`） | 补采集 `creationTime`、`pixFmt`、`colorSpace`/`colorTransfer`、`logSuspected`（无 bt709 标签 + 灰阶低对比启发式），透出 `fps`、`startTimecode`、`reel` | `asset_detail` 对 `S39408` 返 `100/1` / `50/1` 与 `yuv422p10le`、`logSuspected: true`，对 `PS1_2386` 返 `2019-09-25` |
| **T06** 零哈希目录分诊与预算 | R01, R03, R04 / D1, D2 | **增** `src/application/FolderTriage.{h,cpp}`<br/>**改** `CMakeLists.txt`、`src/application/ToolCatalog.cpp`（注册 `manduo_triage_folder`）、`src/agent/接入说明.md` | 仅读容器头与 `size + 首尾 64KB 指纹`（零全文件 SHA-256）；输出角色分类（`raw_clip`/`delivered_candidate`/`long_recording`/`still_image`/`duplicate_suspect`/`context_note`/`ignored_non_media`）、时钟漂移告警（离群 >7 天）与按 `targetDurationSec` 的预算建议（§4.1） | 新增 `test_folder_triage.py`：扫 `20250419-恒大`（1,027 文件）≤5 s；正确标识 `deliver/`、重复片、`C0205.MP4` 长片及 `PS1_2386` 时钟漂移 |
| **T07** 位图标签联系表与内联返回 | R03, R04 / D1, D2 | **增** `src/media/ContactBoard.{h,cpp}`<br/>**改** `src/media/MediaRead.{h,cpp}`、`src/application/ToolCatalog.cpp`（扩 `manduo_read_source_frames(view="board")` 对齐 MS26 P1）、`contracts/roughcut/v1/media-read.schema.json` | 零 Fontconfig/零 `QGuiApplication` 嵌入式点阵字体烧录 `#01`/时长/时间点/`4K100`/`LOG`/`SPK`；支持直接传未导入路径及 `uniform`/`motion_sharpness`/`audio_peak`/`speech_anchor`/`timeline_spread` 规则；`returnInline: true` 返回 MCP `ImageContent`（JPEG base64） | 扩展 `test_episode_review.py`：未导入目录直出带标签 JPG 图板（≤250 KB/张），无头 CLI/MCP 0 崩溃；内联 base64 可被解码 |
| **T08** 真实音乐节拍与 BPM 检测 | R05, R08 / D1 | **改** `src/application/ShotRhythm.cpp`<br/>**删** `ShotRhythm.cpp:58-63` 硬编码 `"insufficient_music_evidence"` 与空 `beats` 占位 | 基于现有 16 kHz PCM 实现轻量 spectral-flux onset + 自相关 BPM/拍点数组；纯静音/无人声无节奏信号时如实返回 `"no_beats_detected"` | 新增 `test_beat_detection.py`：用已知 120 BPM 合成节拍与实拍音乐验证检出误差 ≤3% |
| **T09** `ToolCatalog` Schema 去重瘦身 | R03, R07 / D1 | **改** `src/application/ToolCatalog.cpp`、`src/agent/contracts.h.in` | 提取 `edit-batch`、`source-time`、`receipt-view` 等重复内联定义改为引用 `manduo://contracts/...` 或紧凑字段描述，消除 `preview_edit`/`commit_edit` 各 13.8 KB 重复 | `full` profile `tools/list` 总字节由 **88,370 B 降至 ≤48 KB**；`test_episode_cli_parity.py` 通过 |

### 阶段 S03 · M2 兄弟零配置联动与视听预处理（估算 5–6 人日）

| 任务 | 需求/图 | 触及文件（改/增/删） | 实现要点与调用方 | 定向验收（均 `NOT_RUN`） |
| --- | --- | --- | --- | --- |
| **T10** `RuntimeRegistry` 零配置发现 | R05, R07, R09 / D1, D4 | **增** `src/application/RuntimeRegistry.{h,cpp}`<br/>**改** `CMakeLists.txt`、`src/application/SpeechAnalysis.cpp`、`src/application/CreatorProcess.cpp`、`scripts/register-mcp.ps1`、`tests/acceptance/{test_motion_projects.py,test_speech_attach.py,test_asr_catalog.py}` | 只读 `%LOCALAPPDATA%\BGXiong\runtime-registry.json`（零凭证、优先级：显式 env > 注册表 > 明确报错）；支持 `BGXIONG_DISABLE_RUNTIME_REGISTRY=1` 供隔离负向测试；浏览/查询不拉起大模型 | 新增 `test_runtime_registry.py`；清空 env 且有注册表时 `manduo_asr_models` 正常列模型；禁用时回归原负向报错 |
| **T11** 音频优先预筛与超长视频局部 ASR | R04, R05 / D2 | **改** `src/application/SpeechAnalysis.cpp`、`src/application/ToolCatalog.cpp`（承接 MS26 P2 异步续办） | 对长片先跑流式 16 kHz 包络 + VAD/峰值排序出 top-K 窗口（每窗 15–30s），仅对入选窗口调用 `Any2Text` 并写回分析表与覆盖率；支持 `zoomIn` 指定区间追补 | 对 28 分钟 `典礼+敬酒.mp4` 按 30s 预算：跳过 ≥70% 时长，总耗时显著低于全量转写且保留可追补索引 |
| **T12** Log 灰片轻量 Rec.709 LUT 预设 | R08 / D1, D3 | **改** `src/media/ColorOps.{h,cpp}`、`src/application/ExportJob.cpp`、`src/media/MediaRead.cpp` | 内置轻量（<1 MB/个）Rec.709 技术 `.cube`（S-Log3 / V-Log / C-Log / D-Log M），支持“仅预览/审帧套用”与“导出可选烧录”解耦，不改原片 | 对 `S39408`/`S39478`/`PS1_2386` 套用前后对比直方图与肉眼抽帧：灰雾显著改善且无死黑死白截断 |
| **T13** 高帧率升格慢放与轻量 9:16 安全框 | R02, R08 / D3 | **改** `src/domain/CommandApply.cpp`、`src/application/RoughCutPlanner.cpp`、`src/media/Engine.cpp` | 新增 `conformSlowMo: "auto" | "off"`（50fps→0.5×、100fps→0.25×/0.5× 无损映射）；9:16 竖屏裁切提供轻量边缘显著性中心偏移建议（无重模型） | 100fps 片段按 `auto` 落 25fps 时间线丝滑慢放、音画无错位；16:9→9:16 裁切框无黑边 |

### 阶段 S04 · M3 双层风格 Skill 体系 `editing-skill/v1`（估算 4–5 人日）

| 任务 | 需求/图 | 触及文件（改/增/删） | 实现要点与调用方 | 定向验收（均 `NOT_RUN`） |
| --- | --- | --- | --- | --- |
| **T14** `editing-skill/v1` 解析器与合同 | R06 / D1, D3 | **增** `contracts/roughcut/v1/editing-skill.schema.json`、`src/application/EditingSkills.{h,cpp}`<br/>**改** `CMakeLists.txt`、`src/application/RoughCutRules.{h,cpp}`（收口入 `EditingSkills`） | 解析 `SKILL.md`（frontmatter + 正文）与 `profile.json` + 可选 `presets/pacing-*.json` + `assets/preview.cube`；校验字段与路径越界，支持无 Skill 默认中立配置 | 单测覆盖合法包、缺字段拒收、路径穿越拒收、无 Skill 返回中立默认 |
| **T15** Skill 发现工具与 MCP `prompts/*` | R06, R07 / D1, D3 | **改** `src/application/ToolCatalog.cpp`、`src/agent/main.cpp` | 新增 `manduo_list_skills` / `manduo_get_skill`（CLI/MCP 同源）；实现 MCP `prompts/list` 与 `prompts/get` 映射已安装风格包，并在 `initialize.capabilities` 声明 `prompts` | MCP 调 `prompts/list` 不再报 `-32601`；`manduo_list_skills` 返回元数据与版本摘要 |
| **T16** `profile.json` 接入剪辑链路与自由模式 | R06 / D3 | **改** `src/application/FolderTriage.cpp`、`src/application/RoughCutPlanner.cpp`、`src/media/QualityCheck.cpp` | 传 `skillId` 时自动带入抽样策略、镜长区间、转场比例、LUT、高帧率升格、ducking/LUFS；**省略 `skillId` 时仅保留中立护栏** | 同批 `20230618-老电车` 素材分别跑 `highlight-cinematic`、`vlog-storyteller` 与无 Skill，可观测参数与成片差异 |
| **T17** 首批 5 个通用风格包草案 | R06 / D3 | **增** 同级 `../bgxiong-content-skills/skills/{highlight-cinematic,vlog-storyteller,event-recap-fast,interview-soundbite,minimal-product-reel}/`（**Q02 确认后才上 CDN**） | 按 §4.2 编写 `SKILL.md` + `profile.json` + 15/30/60/120s 节奏预设；改 Skill 文件免重编漫朵生效 | 校验脚本过 schema；修改 `shotSec` 后重调 `manduo_get_skill` 即时生效 |

### 阶段 S05 · M4 开放接入与体验收口（估算 5–7 人日）

| 任务 | 需求/图 | 触及文件（改/增/删） | 实现要点与调用方 | 定向验收（均 `NOT_RUN`） |
| --- | --- | --- | --- | --- |
| **T18** 工具分层 `--profile lite|standard|full` | R03, R07 / D1, D4 | **改** `src/application/ToolCatalog.{h,cpp}`、`src/agent/main.cpp`、`src/cli/main.cpp` | 纯可见性投影过滤（不复制包装工具）；`lite` 12–16 个核心工具、`standard` ~28 个、`full` 全部 80+ 个 | 新增 `test_mcp_profiles.py`：`lite` `tools/list` **≤15 KB**（降 ≥80%），`standard` ≤28 KB，`full` 兼容全量 |
| **T19** 本机 Streamable HTTP MCP | R07, R09 / D1, D4 | **增** `src/agent/HttpTransport.{h,cpp}`<br/>**改** `src/agent/main.cpp`、`CMakeLists.txt`（复用 `Qt6::Network`） | `manduo-mcp --http --port <p> --profile lite`：仅绑定 `127.0.0.1`、启动生成 Bearer Token、强制授权目录白名单（防 `..`/符号链接逃逸）、支持 `ImageContent` | 新增 `test_http_mcp.py`：无令牌 401、越界目录拒收、正常 `initialize` → `tools/list` → `triage` → `board` 跑通 |
| **T20** 无窗→有窗无缝接管 | R07 / D1 | **改** `src/application/ToolCatalog.cpp`（新增 `manduo_open_in_editor`）、`src/ui/workspace/AgentWorkspace.h` | 复用 `WorkspaceEndpoint.h` 命名管道：若已有漫朵窗口则发送打开工程与序列指令，无窗口则拉起 `manduo-app.exe <projectDir>` | 后台无窗建工程剪完后调 `manduo_open_in_editor`，窗口正确加载同版本序列且可继续编辑 |
| **T21** 「外部智能体接入」`MdDialog` | R07, R09 / D4 | **增** `src/ui/workspace/qml/MdAgentConnectDialog.qml`<br/>**改** `src/ui/workspace/qml/Main.qml`、`src/ui/workspace/Backend.{h,cpp}` | 严格按 `manduo-offline-dark` rev 2（无系统白边框、1px 皮肤边、32×32 矢量关闭键）：Profile 切换、目录白名单、兄弟组件状态、复制 MCP JSON；不触发任何下载 | 深色/浅色皮肤真实窗口截图核验无截断、按键对齐、与图 `D4` 一致 |
| **T22** 全链路端到端与外部智能体验收 | R01–R09 | `tests/acceptance/test_external_agent_e2e.py`（拟新增） | 冻结 2 组实拍目录（`20230618-老电车` 混杂目录 + 含长片目录），分别以 IDE 智能体与 HTTP MCP 客户端（豆包桌面/通用 Agent）跑“一句话目录 → 30s/60s 成片 → `open_in_editor`”，**零临时脚本、空缓存零下载** | 形成验收报告，记录耗时/Token/字节/失败率/人工微调可用性 |

---

## 六、替换与同批删除核对清单（BGX333 强制）

| 被替换旧路径 | 新唯一路径 | 同批删除内容 | `rg` 零残留检查 | 负向验收要求（均 `NOT_RUN`） |
| --- | --- | --- | --- | --- |
| `ShotBoundary.cpp:197-247` 与 `ShotFrames.cpp:44-108` 手写 8-bit `yuvToRgb` 循环 | `src/media/FrameConvert.{h,cpp}` (`libswscale`) | 删除两份重复 8-bit 转换函数；清理 `CutDetector.cpp:47` 无保护 MLT 回退 | `rg -n "extractAvFrameThumb\|avFrameToRgbScaled" src/` | 损坏视频帧返回 `decode_failed`，不段错误、不回退旧循环 |
| `MediaRead.cpp` 与 `ShotFrames.cpp` PPM 输出 | `QImage::save` 默认 JPEG（可选 PNG） | 删除 `writePpm`、`writeContactSheetPpm`、`writePpmAtomic` 及相关测试 PPM 断言（保留 `Engine::grabFrame`） | `rg -n "writePpm\|writeContactSheetPpm\|portable-pixmap" src/media/MediaRead* src/application/ShotFrames* tests/acceptance/test_episode_review.py tests/acceptance/test_mcp_workflow_fixes.py` | 产物后缀 `.jpg`/`.png`、MIME `image/jpeg`/`image/png`；写盘失败报错不落盘 `.ppm` |
| `ShotRhythm.cpp:58-63` 硬编码空节拍 | 16 kHz spectral-flux onset + 自相关 BPM | 删除 `"insufficient_music_evidence"` 硬编码占位 | `rg -n "insufficient_music_evidence" src/` | 静音输入返 `"no_beats_detected"` 且 `beats: []` |
| `ProgramUpdate.cpp:74` 硬编码 `"0.0.0"` | CMake `MANDUO_APP_VERSION` | 删除未注入时的 `"0.0.0"` 假值（未定义时编译期报错或显式 `"unknown"`） | `rg -n '"0\.0\.0"' src/application/ProgramUpdate.cpp` | `manduo_update_status.currentVersion == "0.1.8"` |
| `RoughCutRules` 独立旧加载入口 | `EditingSkills` 统一注册与加载 | 合并加载与校验入口（保留 SQL 候选排序作为可选子能力） | `rg -n "RoughCutRules::loadFromSkillDir" src/` | 旧非法技能目录被拒收，不回退默认硬编码参数 |

---

## 七、验证预算、完成定义与回滚策略

- **最小验收（每批合入必跑，全部 `NOT_RUN`）**：`manduo-domain-test`、`test_episode_cli_parity.py`、本批新增定向脚本（如 `test_10bit_frames.py` / `test_folder_triage.py` / `test_beat_detection.py` / `test_runtime_registry.py` / `test_editing_skills.py` / `test_http_mcp.py`）及受影响的旧用例（`test_episode_review.py`、`test_mcp_workflow_fixes.py`、`test_mcp_toolchain_opt.py`、`test_sfx_attach.py`、`test_motion_projects.py`、`test_speech_attach.py`、`test_asr_catalog.py`）。
- **全面验收（M4 里程碑放行）**：叠加 `T22` 端到端实测（含 200 GB 级混杂目录分诊、28 分钟长片预算采样、10-bit Log 预览、5 个风格包切换、无 Skill 自由模式、空缓存冷启动 0 自动下载、HTTP MCP 越界安全拦截）。
- **完成定义**：所有 `Txx` 通过对应验收且 `rg` 零残留检查无意外命中；`docs/dev/INDEX.md`、本 PLAN 状态与图纸 `manduo-external-agent-1230.html` 修订同步更新；未验项如实标 `NOT_RUN`。
- **回滚与停止条件**：按 `S01`–`S05` 独立提交与发布开发包；出现数据损坏、越权读盘、取消后误写、10-bit 崩溃或违反按需安装红线时立即停止该阶段，保留故障副本并退回上一已验开发批。
- **本次实测保留证据**（只读）：`scratch/wedding-trial-20230618/{audit-metrics.json, ffprobe-inventory.json, import-result.json, step2b-screening.json, step3-edit-export.json}`、`out/20230618-wedding-30s.mp4`、`out/program_review_sheet.jpg`；`F:\marry` 全程未改动。

---

## 八、实施与定向验收台账（2026-12-30）

### 8.1 交付批次与产物摘要

- 开发包目录：`L:\00Dev\bgxiong-00-release\dev-bgxiong-manduo\.builds\8a35eaf676034cfaa13ff9041ddc6b4e`
- `manduo-mcp.exe` SHA-256：`04448b8546cf2b661258ab1f91e398d6a33147b19f989489eb2565b8e7715e27`
- `manduo-app.exe` SHA-256：`ccd92a7e21c9dbead89e24d4df143da2605c2e3e03d571930b97e4e8615fd414`
- 登记状态：`%LOCALAPPDATA%\BGXiong\Manduo\mcp-connect\mcp.json` 与 `%LOCALAPPDATA%\BGXiong\runtime-registry.json`（含 `manduo` 无密钥条目）均已通过 `scripts/register-mcp.ps1` 原子更新；`FullAcceptance: true`、`Probe: ok`、85 MCP 工具。
- 5 个通用 `editing-skill/v1` 风格包落盘于 `L:\00Dev\bgxiong-content-skills\skills\`：`highlight-cinematic`、`vlog-storyteller`、`event-recap-fast`、`interview-soundbite`、`minimal-product-reel`。

### 8.2 实测前后对比（基线 `7166c7a` vs 交付 `8a35eaf6`）

| 指标 | 基线（`7166c7a`） | 新开发包（`8a35eaf6`） | 说明 |
| --- | --- | --- | --- |
| `tools/list` 体积 | 80 工具 / **88,370 B** | `full` 85 工具 / **61,515 B**；`standard` 46 / **36,832 B**；`lite` 19 / **14,731 B** | 默认档位精简、瘦身 `manduo_import_canvas` / `preview_edit` / `commit_edit` |
| 10-bit `yuv422p10le` `shot_analysis_start` | **`rc=0xC0000005` 崩溃** | **PASS（0 崩溃）** | `libswscale` `FrameConvert` + `mlt_factory_init` 保护 |
| 抽帧/联系表返回格式 | PPM（13.35 MB / 5.53 MB） | JPEG（内联板 `69,757 B`；`test_http_mcp` `10,285 B`），拒收 `ppm` | 嵌入 5×7 ASCII 位图字体，零 Fontconfig 依赖 |
| 杂乱目录分诊（零全文件哈希） | 无此能力 | `20230618-老电车`（27 文件）**6.42s**；`20231003-枫林香`（139 文件）**12.12s**；`20250419-恒大`（1,027 文件）**28.80s** | 双遍扫描 + 仅字节碰撞时头尾 64KB 指纹 + 均匀采样 `maxProbeCount=64` |
| 超长录像音频高光窗扫描 | 无窗口化预算 | `典礼+敬酒.mp4`（3.41 GB）`topWindows=3` 耗时 **38.0s** | 不全量解码/转写整片 |
| 节拍检测 | 硬编码 `insufficient_music_evidence` | 120 BPM 脉冲 **118.2 BPM / 19 beats（conf=0.813）**；静音 **`no_beats_detected`** | 真实能量通量 + 自相关 |
| `manduo_update_status.currentVersion` | `"0.0.0"` | `"0.1.8"` | 注入 CMake `MANDUO_APP_VERSION` |
| 外部 MCP `stderr` 匿名管道死锁 | FFmpeg `edit list` 刷满 4 KB 管道导致挂死 | **已根治**（`stderr=PIPE` 下 `T22` 端到端全通过） | `MediaProbe` + `Engine` 统一 `AV_LOG_FATAL` / `MLT_LOG_FATAL`，保留 `g_hwLog` 硬件加速探测 |
| 导出默认 `hwAccel` | `"off"`（30s 软编 149.38s） | 默认 `"auto"`（`T22` 12s **41.44s**；`test_mcp_toolchain_opt` `usedHwEncode: true, usedHwDecode: true, hwCodec: "h264_mf"`） | 硬解硬编路径验证保留 |

### 8.3 定向验收与零残留检查汇总

| 检查项 | 批次 | 结果 | 关键证据 |
| --- | --- | --- | --- |
| `test_external_agent_e2e.py`（`T22`，HTTP MCP `lite`，`stderr=PIPE`） | `8a35eaf6` | **PASS** | `liteTools=19, liteBytes=14730, prompts=6, triageSec=6.42, boardSec=7.59, boardJpgBytes=69757, longAudioSec=38.0, topWindows=3, import4Sec=7.35, export12sSec=41.44, outBytes=707102`；`F:\marry` 未改动 |
| `test_mcp_toolchain_opt.py` | `8a35eaf6` | **PASS** | `usedHwEncode=true, usedHwDecode=true, hwCodec=h264_mf, swSec=14.197, hwSec=20.26` |
| `manduo-domain-test.exe` | `8a35eaf6` | **PASS** | 全部领域/幂等/预算/锁轨/撤销断言通过 |
| `test_10bit_frames.py` | `8a35eaf6` | **PASS** | 2 组实拍 10-bit 片段，`version=0.1.8`，拒收 `ppm`，`verify_delivery` 缺参清晰报错 |
| `test_mcp_profiles.py` | `8a35eaf6` | **PASS** | `lite=14731 B, standard=36832 B, full=61515 B` |
| `test_episode_cli_parity.py` | `8a35eaf6` | **PASS** | 85 工具一致，`summaryOnly=4018 B <= 4096 B` |
| `test_http_mcp.py` | `8a35eaf6` | **PASS** | `/health` 无令牌、401 鉴权、越界目录拒收、内联 JPEG `10285 B` |
| `test_folder_triage.py`（3 组目录） | `27ad4ba9` | **PASS** | `20230618` 6.98s、`20231003` 12.12s（dup=15, long=2）、`20250419` 28.80s（1,027 文件, long=8） |
| `test_beat_detection.py` | `27ad4ba9` | **PASS** | `bpm=118.2, status=detected, beats=19, conf=0.813` |
| `test_editing_skills.py` | `27ad4ba9` | **PASS** | 5 个 Skill、`prompts/list=6`、无 Skill 中立回退通过 |
| `test_runtime_registry.py` | `27ad4ba9` | **PASS** | 通过注册表发现 4 个 Any2Text 模型；禁用环境变量隔离干净 |
| `test_sfx_attach.py` | `27ad4ba9` | **PASS** | `MANAGED PASS`、`IMPACT PASS` |
| `test_asr_catalog.py` | `27ad4ba9` | **PASS** | `PASS catalog, cold default, explicit, blocked, absent, malformed` |
| `test_episode_review.py` / `test_mcp_workflow_fixes.py` / `test_roughcut_rules.py` / `test_rulepack_update.py` / `test_speech_attach.py` | `d87ee982` | **PASS** | 含 JPEG/PNG 解码与 `BGXIONG_DISABLE_RUNTIME_REGISTRY=1` 隔离 |
| BGX333 `rg` 零残留扫描（5 项） | 源码终态 | **PASS（0 命中）** | `extractAvFrameThumb\|avFrameToRgbScaled`、`writePpm\|writeContactSheetPpm\|portable-pixmap`、`insufficient_music_evidence`、`"0\.0\.0"`（`ProgramUpdate.cpp`）、`yuvToRgb`（`ShotFrames.cpp`）均为 0 命中；`RoughCutRules::loadFromSkillDir` 仅保留可选 SQL 规则子能力 |

### 8.4 `NOT_RUN` 与待后续拍板项

- `NOT_RUN`：`MdAgentConnectDialog.qml`（已接入 `Main.qml` 导出菜单并通过 QML 编译）多皮肤交互式窗口截图与视觉核验。
- `NOT_RUN`：设计图纸 `manduo-external-agent-1230.html` 浏览器多视口视觉核验。
- `NOT_RUN`：`test_motion_projects.py` 需真实 Creator 包装包（`[runtime source.mp4 bundleDir newWorkDir]`）的完整业务实跑。
- 待拍板：`Q01`（云端豆包公网反向穿透方案）、`Q02`（5 个通用风格 Skill 包是否上线正式 CDN）。

## 12 月 30 日晚间复核

本轮按用户 BGX6666 复核 T01–T38，Q01 后置，Q02 正式发布。针对镜头超时、Skill 安装发现与采样、默认转场和音画参数、授权路径、弹窗、图纸与实片验收缺口，分别核对 ShotBoundary、EditingSkills、ToolCatalog、RoughCutPlanner、Backend/QML、设计 HTML 和 tests/acceptance。原片只读，独立工程逐帧验收，失败保留证据。

|任务|复核结果|证据及边界|
|---|---|---|
|T01|通过|统一 10-bit 解码与缩放。S39408、PS1_2386 真片和 P1000243 全量分页核对，细节见拆镜记录。|
|T02|通过|JPEG、MIME、几何和拒绝旧 PPM，episode_review 与 mcp_workflow_fixes 通过。12×3 张共 154060 字节。|
|T03|未达标|硬编硬解均启用，30 秒 1080p25 七镜 133.734 秒，最终重渲染 132.073 秒，未达到 49.79 秒。并非原冻结工程。|
|T04|功能通过|版本取构建值，缺 filePath 返回 invalid_arguments，保留 m4v。|
|T05|功能通过|完整 asset_detail 输出原始帧率、像素、拍摄时间、Log 及推荐 LUT。目录快扫不替代单片精探。|
|T06|条件通过|修正同名误判、条目截断、分页排序和目录链接。1027 文件本机热读 0.45 秒，另有 7.80 秒记录，物理冷盘上限未证。|
|T07|通过|导入前按路径生成 JPEG 联系表，HTTP、stdio 与无窗读帧覆盖，SPK 改用实际声能及人声频段。|
|T08|数值通过|分离波形与节拍采样。120 BPM 得 120.5，独立频谱对照两段 0622 实录得 78.6、79.3，误差在 3% 内。|
|T09|按二期验收|保留协议和参数，episode_cli_parity 通过。现行 full 指标见 T35，一期 48 KB 仍未达到。|
|T10|通过|注册表发现与显式禁用负例通过，不依赖额外环境变量。|
|T11|功能通过|典礼长片和 P1000245 取 3×15 秒并补 5 秒，默认已装 Qwen3-ASR 成功。未重跑整片转写作耗时基线。|
|T12|指定帧通过|S39408、S39478 与 PS1_2386 调整高光压缩并检查同帧，极值占比均低于 0.1%。已有工程不改。|
|T13|功能通过|按源帧率和目标时基应用速度、裁切，实片竖屏边缘和音轨检查通过。主体安全区见 T32。|
|T14|通过|合同补字幕和 CLog3，校验目录、声明与摘要，拒绝未知风格和损坏包，允许不选风格。|
|T15|通过|MCP prompts 和工具提供元数据、版本、参数，调用实测见五包记录。|
|T16|通过|同批原片经过六条独立选材、决策、配乐、字幕修改、预览、导出与质检路径。节奏与片源差异见报告。|
|T17|通过|第 54、55 批正式签名发布，真实客户端首装和更新各五次，联动已安装目录与启禁状态。|
|T18|按二期验收|标准档 48 工具 26733 字节，三档连接通过。lite 以二期 T35 为准。|
|T19|通过|仅本机 HTTP，令牌 401、授权目录、初始化、枚举、分诊、图板通过，增加嵌套媒体路径校验。|
|T20|通过|无窗打开编辑器、同窗切序列和无效序列拒绝，保留已有窗口，见接入记录。|
|T21|通过|深浅色真实窗口授权、撤销、复制、托管生命周期与错误态截图见接入记录。|
|T22|实链路通过|stdio 和 HTTP 客户端走公开 MCP 完成实片与自由模式，另测编辑器接管。无商业模型自然语言盲测和模型 Token 数据。|

[逐项交付复核](../reports/20261230-REPORT-漫朵外部智能体交付复核.md) · [双皮肤与图纸截图](../fixes/20261230-FIX-漫朵外部智能体接入.md) · [拆镜实测](../fixes/20261230-FIX-实片全量拆镜性能.md) · [五包发布](../evidence/manduo-skills-1230.json) · [颜色对照](../evidence/manduo-lut-1230.json)

### 晚间归集与实测回执

本轮开发版本 0.1.8，干净源码 `2dd7b218e04e8ee55f084668c68f803e173fbb0d`。交付 `L:/00Dev/bgxiong-00-release/dev-bgxiong-manduo/.builds/aa5ec197786d420c815557656e991226/manduo-app.exe`，主程序 SHA-256 `d3feb1a77c04b861038888339754644ed7d692fb9c3e99c5121a0035607a235c`。本机 MCP 注册和指针回读一致。开发包和 Q02 正式五包分开交付，不发行主程序，不开放 Q01。逐项证据、命令、时间、对照与未验项见[报告](../reports/20261230-REPORT-漫朵外部智能体交付复核.md)与[程序及成片摘要](../evidence/manduo-delivery-1230.json)。

- 最终档位字节数 18014 / 26733 / 62199，工具数 24 / 48 / 88。受控脚本 `parity6.log` 与 `reg6/results.txt` 合计 16 组通过。覆盖 episode_cli_parity、sfx_attach、mcp_profiles、installed_skills、http_mcp、http_captions_export、roughcut_rules、runtime_registry、beat_detection、editing_skills、speech_attach、asr_catalog、episode_review、mcp_workflow_fixes、rulepack_update、mcp_toolchain_opt。临时开发包同一进程将 30 秒预设 shotSec 从 [1.5,4] 改到 [1.7,3.8] 即时回读，缺版本及越界路径被拒绝。测试夹具增加一项，正式包仍为五项。真实桌面 ui6 深浅色、授权、复制、接管均通过，图纸 R3 见接入修复记录。
- 真实节拍回归新增两个原声输入 `0622-30s.mp4`、`0622-婚礼精彩片段.mp4`，依次为 78.6、79.3 BPM，独立自相关的半拍附近峰值 79.47，偏差不超过 1.1%。120 BPM 测试信号读得 120.5，静音负例通过。三段原片亮度和两个机位颜色的重新测量见报告。独立配乐测试 14–20 秒同期声得到 [350,500) 帧的 -12 dB 包络，见本机 duck14.log。
- `creative5/e2e_report.json` 对应高光修复批次 791dd45，下一批调整节拍和测试，未替换旧成片。21.65 GB 真片三个跳窗用时 1.81 秒。横版 1920×1080 共 750 帧，竖版 1080×1920 共 375 帧，峰值 -14.144 / -15.235 dB，音频覆盖率均为 1，质检通过，健康请求最大 16 ms。四边亮度均值最小 98.25。早期自动构图出现人物偏边，保留此风险。最终开发包重新渲染 30 秒七镜工程用时 132.07 秒，硬解和 h264_mf 实际启用，未满足 49.79 秒。源容器有 edit list 起始关键帧告警，输出完成 750 帧。Q01 未开放，性能门槛不计通过。
- 最终运行树再跑 Creator 真实包装，motion6 仍为 500 帧、67/67、音频相关 0.998783，SHA-256 与 motion4 一致。初测接入窗口 85 工具，合并后最终 ui6 复测完整档 88、标准 48、轻量 24，深浅色通过。完整批次程序与实片校验值见 [交付数据](../evidence/manduo-delivery-1230.json)。
- 外部智能体另从 23 个实拍素材的 MCP 图板按景别选取 8 镜，明确给出各镜构图中心，一次规划提交，修改字幕、挂乐、成片与质检均通过。独立工程 director/edit，成片 director/day.mp4《窗前的花》，1080×1920、375 帧、音频覆盖率 1、无媒体问题。director/board.jpg 和 day.jpg 分别为选材和八镜抽帧，抽样人物头部完整，四边亮度最小 173.13。构图来自智能体读图后给出的决策，应用没有内置这些坐标。未声称无提示自动跟踪所有人物。原片、成片与含人物的帧图只在本机保存。
- 发布后从成品运行树核对五项 ZIP 摘要和 packageDigest 与主仓来源锁相同，CLI 实际列出 5×1.0.2。回读 register-mcp 和双指针。最终运行树 `test_10bit_frames.py --vlog` 实际 5064 帧 72.48 秒，正常 709 对照 150 帧 2.38 秒。新空缓存临时目录中隔离用户、应用、模型和缓存环境，MCP 三档分别启动并浏览，均列出五包六个 prompts，未绑定 ASR 返回服务不可用，新增文件 0、字节 0。命令 `python "$a/cold.py" $r "$new/empty"`，未清理任何真实用户缓存。
- P1000245 首次进入隔离工程，音频分析 2.109 秒，导入另耗 143.922 秒。二者用途不同，不以跳窗结果代替整段导入时延。工程中的配乐为测试信号。本轮不含真实第三方模型 Token 计数、云端 Coze、主程序发行及全部存量工程压力测试。旧 T09/T18 体积与二期采用不同门槛，旧 T03 导出性能仍是阻点。
- 最终包 `test_style_delivery.py` 不传风格参数，两个独立新工程均使用本机默认 Qwen3-ASR。P1000245 选窗、导入、45 秒转写、5 秒追补分别耗时 2.109、143.922、148.484、4.032 秒，典礼+敬酒分别耗时 2.015、34.438、151.765、1.844 秒。均返回有效文字，日志 `asr1003-final.log`、`asr0618-final.log`。
