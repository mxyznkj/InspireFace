# PLAN — InspireFace 内部动态 ROI 切分、拼图与单实例跟踪

日期：2026-12-23  
状态：实施中（核心代码已落地，构建与运行验证中）  
前置方案：`gst-plugins-mxy/doc/20261223-分场景动态差分ROI自适应缩放与拼图人脸检测PLAN.md`  
主要仓库：`InspireFace`；集成验证：`gst-plugins-mxy` 的 split / edge / rt_display

---

## 1. 评审结论

将切分、差分调度、尺度自适应和拼图下沉到 InspireFace 内部，**可行，且比插件侧“每个 crop 一个 Session”更适合保留连续跟踪语义**。

核心不是把整张原图替换成不断变化的 crop 后再调用现有 `UpdateStream`，而是把内部流程拆成：

```text
原图 FrameProcess
  → 检测前端：固定切分 / 动态 ROI / 动态拼图
  → bbox + 五点统一还原到全图规范坐标
  → 全图 NMS、max-faces 截断
  → 同一个 BYTETracker 或同一组 LightTrack 状态
  → 原图坐标 Token
  → 使用原图 FrameProcess + 原图五点做仿射和特征提取
```

检测器的输入画面可以逐帧变化，但 Tracker 的坐标系、调用顺序和生命周期始终属于同一个完整视频场景。因此：

- 一个 InspireFace Session 即可处理所有 crop / mosaic，无需按窗口创建 Session；
- split/edge 也可以评估动态 ROI 和拼图，不再受前置方案中“动态拼图只能 always-detect”的架构限制；
- 不需要 `object_id=0` 或每帧强制 Token 识别来规避局部 track ID，现有 `recog-interval`、best-shot 和 track 生命周期可以保留；
- Token 不从低分辨率 crop 或拼图提特征，继续使用原图，避免引入二次缩放和不同特征空间的问题。

该方案消除的是**跨 crop Session 的人为轨迹断裂**，不承诺人脸永不换 ID。遮挡、检测缺失、大幅度运动和 BYTETracker 关联失败仍需通过算法质量验收。

建议先完成“固定网格 + 单 Tracker”的最小闭环，再逐项加入差分、尺度自适应和拼图。第一阶段就能验证最关键的架构假设。

## 2. 已核实的代码依据与改造边界

### 2.1 检测和跟踪可以解耦

- `FaceTrackModule::UpdateStream` 负责检测调度、调用 `DetectFace`，再执行 `TrackFace`：`cpp/inspireface/track_module/face_track_module.cpp:266`。
- `DetectFace` 当前直接对一张 preview 调检测器，并将结果交给 BYTETracker 或 LightTrack 候选列表：`cpp/inspireface/track_module/face_track_module.cpp:385`。
- TRACK_BY_DETECT 每帧调用同一个 `m_TbD_tracker_->update(objects)`：`cpp/inspireface/track_module/face_track_module.cpp:410`。即使某帧没有检测对象，也应继续 update，维持 Kalman 预测和丢失计时。
- LIGHT_TRACK 在非检测帧使用已有 FaceObject 跟踪，检测帧会对已有跟踪区域涂黑以发现新人：`cpp/inspireface/track_module/face_track_module.cpp:276`、`cpp/inspireface/track_module/face_track_module.cpp:376`。

因此改造点应位于“生成检测器输入”和“FaceLoc 汇总”两处，不应为每个 tile 创建 `FaceTrackModule` 或 BYTETracker。

### 2.2 坐标必须分层处理

当前检测框和检测器五点位于 preview 坐标，`TrackFace` 再通过 `image.GetAffineMatrix()` 映射到输出原图坐标：`cpp/inspireface/track_module/face_track_module.cpp:102`。

内部切分采用三个坐标层：

1. **输出原图坐标 O**：SDK 返回给调用方、Token 序列化和特征提取使用的坐标；
2. **旋转后的原尺寸规范坐标 R**：所有 tile 检测结果先汇总到这里；
3. **tile / mosaic 局部坐标 T**：单次检测器输出坐标。

启用切分的检测帧将 preview scale 固定为 1，使现有旋转映射只负责 `R → O`，不再承担整图缩小。每个 tile 保存 `R ↔ T` 的仿射/平移缩放记录，检测框和五点先执行 `T → R`，后续沿用现有 `R → O` 流程。禁止把局部框直接送入全图 Tracker，也禁止重复执行旋转或缩放。

不应强制生成完整的原尺寸 BGR 图。优先通过 `FrameProcess` 的仿射取图直接生成 tile/mosaic，避免 4K 整帧额外拷贝；实现时新增受控的 crop/scale/mosaic 图像操作，并复用 CPU/RGA 后端能力。

### 2.3 Token 和特征提取保持原路径

- Token 来自跟踪后的 `FaceObjectInternal` 序列化：`cpp/inspireface/engine/face_session.cpp:79`。
- `HFFaceFeatureExtract*` 接收原图 stream 和 Token：`cpp/inspireface/c_api/inspireface.h:820`。
- 特征提取使用 Token 五点在原图上估计相似变换并裁出 112×112：`cpp/inspireface/recognition_module/face_feature_extraction_module.cpp:49`。

只要 `T → R → O` 的五点还原正确，调用方无感知，Token ABI、下游特征匹配和 `recog-interval` 均无需改变。检测模型为 320 不会把识别模型输入也变成 320；识别质量只间接受检测框和五点精度影响。

### 2.4 检测器输入与全局结果约束

- `FaceDetectAdapt` 已将任意输入等比缩放并左上 padding 到模型正方形输入，输出再除 scale 返回输入图坐标：`cpp/inspireface/track_module/face_detect/face_detect_adapt.cpp:15`。
- 固定 tile 可复用该行为；mosaic 画布应直接构造成模型输入尺寸，避免二次 letterbox。
- 每个 tile 内部 NMS 之后，必须在 R 坐标再做一次全局 NMS，然后执行 `max_detect_face` 截断。不能按 tile 分别消耗 max-faces 配额。
- `HFSessionSetFilterMinimumFacePixelSize` 的语义继续按输出原图人脸尺寸执行；切分结果进入 R 后使用 scale=1 过滤，不能误用 tile 缩放比重复过滤。

### 2.5 公开配置需要保持 ABI 兼容

现有 `HFSessionCustomParameter` 在 `HFCreateInspireFaceSession` 中按值传参：`cpp/inspireface/c_api/inspireface.h:474`、`cpp/inspireface/c_api/inspireface.h:546`。直接向该结构体追加字段会破坏旧调用方与新库的二进制兼容。

采用新增版本化配置和创建接口，旧接口作为切分关闭的包装路径保留：

```c
typedef enum HFFaceDetectTileMode {
    HF_FACE_DETECT_TILE_DISABLED = 0,
    HF_FACE_DETECT_TILE_FIXED_GRID = 1,
    HF_FACE_DETECT_TILE_DYNAMIC_ROI = 2,
    HF_FACE_DETECT_TILE_DYNAMIC_MOSAIC = 3,
} HFFaceDetectTileMode;

typedef struct HFFaceDetectTileConfig {
    HInt32 struct_size;
    HInt32 version;
    HFFaceDetectTileMode mode;

    // 固定网格/自动几何；tile_width/height 为 0 时自动求解
    HInt32 tile_width;
    HInt32 tile_height;
    HInt32 max_detect_width;
    HInt32 max_detect_height;
    HInt32 tile_overlap_x_pct;
    HInt32 tile_overlap_y_pct;
    HFloat max_aspect;

    // 推理并发与 coarse 大脸通道；Tracker 始终为单实例
    HInt32 detect_workers;
    HInt32 enable_coarse_lane;
    HInt32 coarse_min_face_pct;
    HInt32 coarse_detect_interval_frames;

    // 差分调度与全覆盖兜底
    HInt32 enable_frame_diff;
    HInt32 diff_width;
    HInt32 diff_block_size;
    HInt32 full_detect_interval_ms;
    HInt32 active_roi_ttl_ms;
    HInt32 scene_change_ratio_pct;
    HInt32 max_motion_area_pct;

    // 尺度、动态 ROI 与拼图
    HInt32 enable_adaptive_scale;
    HInt32 adaptive_min_tile_size;
    HInt32 adaptive_max_tile_size;
    HInt32 scale_cooldown_ms;
    HInt32 max_dynamic_rois;
    HInt32 max_roi_upscale_x100;
    HInt32 mosaic_gutter_px;

    // 安全预算，超限必须回退到仍覆盖全图的保守几何
    HInt32 max_tiles_per_frame;
    HInt32 max_mosaic_canvases;
} HFFaceDetectTileConfig;

HResult HFInitFaceDetectTileConfig(PHFFaceDetectTileConfig config);

HResult HFCreateInspireFaceSessionEx(
    HFSessionCustomParameter parameter,
    HFDetectMode detect_mode,
    HInt32 max_detect_face_num,
    HInt32 detect_pixel_level,
    HInt32 track_by_detect_mode_fps,
    const HFFaceDetectTileConfig* tile_config,
    PHFSession handle);
```

具体字段在实现前随接口评审冻结。要求：

- `tile_config=nullptr` 或 mode=DISABLED 时与旧路径一致，默认关闭；
- `detect_pixel_level` 继续选择 160/320/640 检测模型，模型尺寸不与 crop 尺寸混为一个参数；
- 校验 struct_size/version、非法重叠、零尺寸、任务上限和不支持的模式组合，失败返回明确错误；
- C++ API 增加带 `DetectionTileConfig` 的 Create 重载，内部 `FaceSession::Configuration` 接收同一配置；
- 切分启用时，运行时 `HFSessionSetTrackPreviewSize` 返回 `HERR_INVALID_PARAM`，防止破坏规范坐标；调试接口补充 tile/canvas 统计，避免复用含义模糊的 preview debug 值。

### 2.6 性能参数与 edge 配置映射

edge 当前权威配置位于 `server/app/edge/internal/facesplit/env.go:11` 和 `server/app/edge/internal/facesplit/tiling.go:40`。内部实现直接继承其自动几何求解目标：在单窗边长和宽高比硬约束下选择最少窗口，窗数并列时选择最接近正方形的方案；单边网格搜索上限 12，仅用于防止异常配置导致失控。

C 调用方必须先使用 `HFInitFaceDetectTileConfig` 初始化结构体，再修改目标字段；C++ 调用方使用 `DetectionTileConfig` 的默认构造。初始化后各字段按显式值生效，0 可表示自动几何、关闭约束或关闭开关。首组默认值如下，均为首轮标定起点，最终按平台和录像 A/B 固化。

| 参数 | 初始默认值 | edge 对应配置 | 作用与调优方向 |
|---|---:|---|---|
| `tile_width/tile_height` | 0/0 | 自动求解后的 `DUAL_CROP_WIDTH/HEIGHT` | 均大于 0 时使用手动固定窗；任一未设置时自动求解 |
| `max_detect_width` | 1280 | `engine.faceSplit.maxDetectWidth` | 自动几何单窗宽度硬上限；调小增加窗口数和源像素密度 |
| `max_detect_height` | 1200 | `engine.faceSplit.maxDetectHeight` | 单窗高度硬上限；与宽度共同控制总行数 |
| `tile_overlap_x_pct` | 40 | `tileOverlapXPct` | 水平重叠率；增大有利于跨缝人脸，但增加重复推理面积 |
| `tile_overlap_y_pct` | 25 | `tileOverlapYPct` | 垂直重叠率；同样需权衡边界召回和计算量 |
| `max_aspect` | 1.2 | `maxAspect` | 限制矩形窗变形；0=关闭宽高比约束并回退仅边长约束 |
| `detect_workers` | 1 | `detectThreads`（edge 默认上限 8） | 检测任务并发上限，有效值=min(任务数,配置)；不影响单 Tracker 语义 |
| `enable_coarse_lane` | 1 | `coarseLane` | 窗口数>2 时追加整帧大脸通道；关闭可减少一次检测但有超窗大脸漏检风险 |
| `coarse_min_face_pct` | 100 | `coarseMinFacePct` | coarse 门限=min(窗宽,窗高)×百分比；保持 100 形成尺寸硬分区 |
| `coarse_detect_interval_frames` | 1 | 新增 | coarse 通道调用间隔；大于 1 可降负载，需验证大脸轨迹和首次检出延迟 |
| `diff_width` | 320 | 前置方案建议值 | 差分亮度图宽度；调小降低 CPU 成本，但弱运动和小 ROI 分辨率下降 |
| `diff_block_size` | 16 | 前置方案建议值 | 差分 block 边长；大 block 更抗噪，小 block 更精细 |
| `full_detect_interval_ms` | 2000 | 前置方案建议值 | 周期全覆盖间隔；调小提高静止新人发现速度并增加峰值负载 |
| `active_roi_ttl_ms` | 1000 | 前置方案建议值 | 活动目标 ROI 保持时间；过短可能漏静止目标，过长增加检测面积 |
| `scene_change_ratio_pct` | 60 | 新增 | 变化 block 占比达到阈值时视为场景/照度大变，直接全覆盖 |
| `max_motion_area_pct` | 50 | 新增 | 动态任务面积超过该比例时直接走固定网格，避免动态调度反增开销 |
| `adaptive_min_tile_size` | 512 | 前置方案量化档起点 | 自适应源窗口长边下限；防止过密切分和过度放大 |
| `adaptive_max_tile_size` | 2048 | 前置方案量化档起点 | 自适应源窗口长边上限；限制小脸被缩得过小 |
| `scale_cooldown_ms` | 2000 | 新增 | 尺度档调整冷却时间，抑制频繁变动和预处理抖动 |
| `max_dynamic_rois` | 32 | 新增 | 单帧动态 ROI 数上限；超限合并 ROI 或回退固定网格 |
| `max_roi_upscale_x100` | 200 | 新增 | ROI 最大放大 2 倍，避免小区域无意义地占满画布 |
| `mosaic_gutter_px` | 8 | 新增 | 拼图有效区间隔，抑制跨 tile 假框和边界污染 |
| `max_tiles_per_frame` | 128 | 求解器 12×12 安全上限的预算化 | 固定网格任务安全上限；不得通过丢弃尾部窗口来限流 |
| `max_mosaic_canvases` | 8 | 新增 | 单帧拼图 canvas 上限；超限回退固定网格 |
| `detect_pixel_level` | 320 | `detectSize` | 沿用现有创建参数，选择 320/640 模型，不在 tile config 重复定义 |
| `max_detect_face_num` | 沿用调用方 | `maxFaces` | 全图 NMS 后统一截断，不按 tile 分配 |
| `track_by_detect_mode_fps` | 沿用调用方 | 视频源 FPS | 保持 BYTETracker 时间参数与输入帧率一致 |

自动几何默认结果与 edge 对拍基线保持一致：

| 输入 | 网格 | 窗口 | 水平/垂直重叠 | coarse 最小人脸 |
|---|---|---|---|---|
| 1280×720 | 1×1 | 不切分 | 0/0 | 不启用 |
| 1920×1080 | 2×1 | 1200×1080 | 480/0 | 不启用 |
| 2560×1440 | 4×2 | 915×823 | 366/205 | 823 |
| 3840×2160 | 6×3 | 960×864 | 384/216 | 864 |

参数语义补充：

- `coarse_min_face_pct` 默认 100 是质量约束。edge 已记录调到 75 会扩大双通道竞争带并导致轨迹闪变，不能把它当作普通降负载参数随意调低。
- `detect_workers>1` 需要独立 detector 推理上下文和各自图像 processor，不能并发调用同一个 `FaceDetectAdapt`。Phase 1 仅接受 1； detector pool 落地后才开放 2～8，并单独验收模型内存。无论 worker 数多少，全图 Tracker 都只有一个。
- 任务预算只用于触发保守回退，不能通过丢区域满足预算。动态模式超限先回退固定网格；固定网格也超预算时自动增大窗口、降低网格密度以保持全图覆盖，并输出明确告警和召回风险指标。
- `recogInterval`、`asyncDetect`、喂帧 FPS、管线队列和 split 全局并发仍属于 edge/插件层性能参数，不塞进 InspireFace 检测配置。edge 实时默认识别间隔 20、异步文件默认 1 可继续沿用；内部切分迁移后二者语义不变。
- 图像缓冲复用、批量 crop/resize、CPU/RGA 后端选择属于实现优化，通过现有图像后端配置控制，不新增相互冲突的开关。

## 3. 检测前端设计

### 3.1 统一任务和变换记录

新增内部 `DetectionTilingModule`，输入为 FrameProcess、当前跟踪框、差分状态和尺度表，输出为规范坐标 R 下的 `FaceLocList`。

每个检测任务记录：

```text
DetectTask {
  source_rect_r       // R 中的源区域
  tile_content_rect   // 检测输入中的有效内容区域
  scale_r_to_tile
  canvas_index
  region_id           // 固定空间区域，供尺度表使用
  deterministic_order
}
```

处理顺序固定为：

1. 确定本帧需要覆盖的固定窗口或动态 ROI；
2. 按模型输入尺寸生成独立 tile 或 mosaic canvas；
3. 顺序调用同一个 detector，首版不并发访问 `FaceDetectAdapt` 的内部 processor/model 状态；
4. 过滤 padding/gutter、非归属区域和不可靠的边界截断框；
5. bbox 与五点逆变换到 R；
6. 全图 NMS、稳定排序、max-faces 截断，再进入现有 DetectFace 后半段。

“单 Session”不等于“整帧只推理一次”。首版优先正确性和单模型内存收益；若串行多 tile 延迟不达标，再评估独立 detector worker pool，但全图仍只保留一个 Tracker。

### 3.2 固定网格

固定网格是首个落地能力：

- 源区域定义在 R 坐标，支持宽高、水平/垂直重叠和边缘补齐；
- 所有窗口每帧按确定顺序检测，结果统一还原；
- 保留一个 coarse 大脸通道，防止大脸跨窗截断；
- 几何变化只重建检测任务，不重建 Tracker；
- 分辨率、旋转或场景代次变化时清空差分和尺度状态；Tracker 是否清空按现有分辨率变化语义处理并记录原因。

### 3.3 差分调度

差分只决定“本轮哪些区域需要检测”，不能判定人脸是否存在：

- 低分辨率亮度图按 block 双阈值计算变化，形态学膨胀后生成运动候选；
- 活动人脸 ROI 由全图 Tracker 直接提供，按当前框、运动方向和检测间隔扩张；
- 首帧、周期全量、大面积照度变化、镜头运动、参考帧无效和任务异常时回退到保守固定网格全覆盖；
- 静止新人由周期全量发现，静止的已跟踪人脸由活动 ROI 或 LightTrack 保持；
- 任务数、总源面积和 canvas 数超预算时回退，不允许任务爆炸；
- TRACK_BY_DETECT 即使本轮检测列表为空，也调用 BYTETracker update；
- LIGHT_TRACK 的检测帧需要在 tile 内同步应用已有跟踪区域遮罩，保持当前“避免重复发现旧人脸”的语义；
- 输出最近一次各区域实际检测时间和结果年龄，禁止无限沿用陈旧检测状态。

重叠区域合并作为固定网格差分调度的局部优化：变化 block 在全图规范坐标中统一聚类。若相邻两个固定窗口仅因共享重叠区变化而被同时选中，则对变化外接框增加人脸上下文、按 32 像素量化，生成一个临时 ROI 替代两次检测。候选 ROI 不得降低有效人脸尺度，活动轨迹位于重叠区之外时不得合并。临时检测只覆盖局部，不能重置两个固定窗口的周期全量时间；其他独立变化区域仍按原任务执行。动态 ROI 模式先聚类再生成任务，天然避免同一变化区域被重复检测。

### 3.4 区域尺度自适应

尺度表绑定固定摄像头下的固定空间 region，不绑定瞬态运动框或 mosaic 槽位。

对模型输入边长 S、区域源窗口长边 D、原图人脸短边 f：

```text
f_model = f × S / D
要求 f_model ≥ F_detect_safe(S)
若关注识别五点质量，还需满足 F_landmark_safe(S)
D ≤ S × f / max(F_detect_safe(S), F_landmark_safe(S))
```

`F_safe` 必须分别针对 320 和 640 模型实测，不能直接假定二者阈值相同或严格成 2 倍关系。

更新规则沿用前置方案的保守原则：冷启动全覆盖、合格样本低分位、小脸快速缩档、大脸缓慢扩档、量化档位、回滞、冷却、场景代次和周期密集校验。几何变化不重建 Session/Tracker，但需记录尺度变化和对应轨迹质量。

### 3.5 动态拼图

- 对运动 ROI 与活动人脸 ROI 增加上下文和边界保护，必要时先合并；
- 根据区域尺度表确定缩放，限制无意义放大；
- 使用确定性的 shelf/skyline 装箱，tile 间设置 gutter，空白填固定背景；
- 画布直接等于检测模型输入尺寸；
- 按 bbox 中心归属有效 tile；中心在 gutter/padding 的框丢弃；
- 对贴 tile 内容边界且并非真实源图边界的框进行截断判断，依赖重叠区域中的完整实例，不能简单保留所有跨边界框；
- 全部框和五点逆变换到 R 后做全局 NMS；
- 溢出时生成下一画布，超过预算回退固定网格；
- mosaic 槽位、region_id 和 detector 调用顺序均不参与 track ID 生成。

## 4. 320×320 与 640×640 选型

### 4.1 不能只看单次推理耗时

同一源区域、同一 crop 几何下，640 会把人脸放大约 2 倍，通常更有利于小脸和五点稳定性，但输入像素、anchor 和解码结果约增至 4 倍。当前 stride 为 8/16/32，理论 anchor 数由 320 的 4200 增至 640 的 16800：`cpp/inspireface/track_module/face_detect/face_detect_adapt.cpp:49`、`cpp/inspireface/track_module/face_detect/face_detect_adapt.cpp:102`。

若要求相同的模型人脸像素：

```text
f × 320 / D_320 ≈ f × 640 / D_640
=> D_320 ≈ D_640 / 2
```

即一个 640 窗口覆盖的源面积，约需四个同长宽比的 320 窗口覆盖。等召回比较时，320 单次推理更快并不代表整帧必然快 4 倍，需要计入更多调用、预处理、边界重复和 NMS。

### 4.2 切分场景的建议

**建议首版动态稀疏 ROI / mosaic 默认 320，保留 640 作为质量档，最终由 Phase 0 数据决定生产默认值。**

320 更适合：

- ROI 稀疏、单画布内容少，640  padding 浪费明显；
- 需要降低单次延迟和峰值内存；
- 切分后人脸已被放大到 320 模型的可靠检测区间；
- 希望通过小画布获得更细的任务调度粒度。

640 更适合：

- 运动区域大、ROI 密集，320 需要明显更多画布；
- 极小人脸、低清晰度或五点稳定性优先；
- 大面积固定网格中希望减少调用次数和 tile 接缝；
- 实测证明同覆盖率下端到端性能不劣于 320。

Token 特征始终从原图提取，因此 320/640 选型应以检测召回、五点误差、跟踪稳定性和全链路成本为依据，不能把识别网络计算量误算为两者的差异。

### 4.3 公平对拍矩阵

至少比较：

1. 不开启切分：整图 320、整图 640；
2. 固定网格：320 小窗口、640 大窗口，以及相同源覆盖面积组合；
3. 动态 ROI：320、640；
4. 动态 mosaic：320、640；
5. 相同 crop 几何对照和相同有效人脸像素对照，二者分开报告。

记录按原图人脸尺寸分桶的召回/误检、五点归一化误差、同人特征余弦、ID switch、轨迹片段数、首次检出延迟、每秒 canvas 数、预处理/推理/解码/NMS/Token 耗时、p95 延迟、CPU/NPU/GPU 和 RSS。

模型尺寸只在实例化时选择，首版不做逐帧动态加载或切换模型。

## 5. 分阶段实施

### Phase 0：基线、数据集和模型标定

1. 固定 1080p/2K/4K 录像和标注，覆盖稀疏/拥挤、近大远小、静止人、静止新人、进出、遮挡、慢运动、光照变化、镜头运动和跨原 dual-crop 边界的人脸。
2. 记录当前 InspireFace 整图和插件 dual-crop 的检测、跟踪、Token、端到端性能及 ID 指标。
3. 对 320/640 做尺度和 crop 扫描，分别得到检测安全尺度与五点可靠尺度。
4. 将 edge `AutoTilingConfig` 默认几何、720P/1080P/2K/4K 结果和 coarse 尺寸门限移植为内部实现的确定性对拍用例；同时覆盖手动 tile 参数。
5. 建立统一回放工具和机器可读报告，后续所有阶段使用相同帧序列、检测阈值、max-faces 和识别配置。

**门禁**：能够按人脸尺度、区域和 track 解释差异，基线结果可重复。

### Phase 1：固定网格 + 单 Tracker 最小闭环

1. 新增内部配置、版本化 C Ex 创建接口和 C++ Create 重载；旧接口默认关闭。
2. 实现 `DetectionTilingModule`、固定网格、规范坐标 R、bbox/五点逆变换、全局 NMS 和全局 max-faces。
3. 接入 ALWAYS_DETECT、LIGHT_TRACK、TRACK_BY_DETECT；TRACK_BY_DETECT 保持每帧一次全图 Tracker update。
4. Token 和特征提取保持公开路径不变，验证旋转 0/90/180/270、最小人脸过滤和原图特征。
5. 首版 detector 串行执行，统计单 Session 的模型内存和多 tile 延迟。

**门禁**：与插件多 Session dual-crop 相比，跨窗轨迹不被人为切换；全图 ID switch/轨迹碎片不增加；各尺寸人脸召回下降不超过 1 个百分点；Token 特征匹配正确率不下降。未通过则不进入动态几何。

### Phase 2：差分调度与区域尺度自适应

1. 加入亮度 block 差分、活动 track ROI、周期全量、大面积变化回退和结果年龄。
2. 加入固定区域尺度表、量化、回滞、冷启动和场景代次。
3. 几何变化只更新检测任务，保持 Tracker 连续。
4. 对 LIGHT_TRACK 验证遮罩语义，对 TRACK_BY_DETECT 验证空检测帧的 update 和 lost 生命周期。

**门禁**：静止新人和静止人脸无长期漏失；稀疏场景端到端检测识别耗时至少下降 20%；高运动回退开销相对固定网格增加不超过 5%；轨迹质量不下降。

### Phase 3：动态 ROI 与 mosaic

1. 实现 ROI 合并、尺度约束、确定性装箱、gutter、溢出和任务预算。
2. 实现中心归属、边界截断过滤和全局 NMS。
3. 分别对 320/640 做等有效尺度与等源覆盖面积对拍，确定各目标平台推荐档位。
4. 在 split/edge 直接验证真实全图 track ID 和 best-shot，不采用 object_id=0 的绕行方案。

**门禁**：拼图相对“仅动态 ROI”有端到端增量收益；五点与特征质量不下降；split/edge 的 ID switch 和轨迹碎片不增加；异常运动能自动回退。

### Phase 4：插件迁移和生产发布

1. `gst-plugins-mxy` 新增 InspireFace 内部切分配置，优先用单 Session 内部路径替代生产 dual-crop；保留旧 dual-crop 一键回退和对拍开关。
2. split/edge 使用真实全图 track；rt_display 保留现有 render_box 绑定、通知节流和 nodata 语义。
3. 更新 C/C++ API、配置说明、错误码、插件属性和 AGENTS；清理所有描述旧 preview/crop 坐标假设的注释。
4. 在 x86 CPU、NVIDIA、RK3588 上运行单元测试、回放、插件集成和长时间压力测试。

## 6. 测试与验收

### 6.1 几何和状态单元测试

在现有 `cpp/test/unit` Catch2 体系增加：

- tile/canvas 装箱无重叠、gutter、确定性、边界、溢出和预算回退；
- bbox 与五点在 O/R/T 间往返，0/90/180/270 旋转误差不超过 1 像素取整误差；
- detector 自身 letterbox 与 mosaic scale 不重复计算；
- padding/gutter 假框、中心归属、边界截断、重叠重复框和全局 NMS；
- min-face 在原图坐标只过滤一次，max-faces 全局只截断一次；
- 首帧、周期全量、静止、慢运动、噪声、全屏照度变化、场景切换；
- TRACK_BY_DETECT 空帧仍更新，LIGHT_TRACK 遮罩与丢失恢复一致；
- ClearTrackingFace、输入尺寸/旋转变化后的差分和尺度状态复位；
- 旧创建接口 ABI 行为不变，Ex 配置校验和默认关闭行为正确；
- edge 四档分辨率几何、重叠和 coarse 门限逐值对拍，手动/自动几何互斥和零值默认行为正确；
- worker 数不超任务数和配置上界，detector pool 不共享非线程安全状态，Tracker 始终单实例；
- tile/ROI/canvas 超预算时回退仍覆盖全图，禁止静默丢弃尾部区域。

### 6.2 端到端算法测试

- 同一视频关闭/开启切分，对比检测框、五点、trackId、trackCount、Token 和特征；
- 人脸跨 tile、跨 mosaic 槽位、跨区域尺度档时 track 不重置；
- 多人交叉、遮挡、短暂时失、重新进入和拥挤场景；
- 检测后立即 Token 提取，以及按 recog-interval 延迟 Token 提取，均使用对应原图 stream；
- 320/640 分尺寸、分场景输出质量与性能报告；
- ASan/LSan 和长时间随机帧序列检查越界、泄漏、任务失控和状态污染。

### 6.3 生产验收指标

首轮建议门槛，可在 Phase 0 后评审调整：

- 整体及各小人脸分桶召回相对固定网格基线下降不超过 1 个百分点；
- 同一全图 Tracker 下，跨窗不产生 Session 切换导致的 ID 变化，整体 ID switch/轨迹碎片不高于基线；
- 五点误差、身份匹配正确率和 best-shot 质量不下降；
- 稀疏目标场景检测识别总耗时下降至少 20%；
- 高运动/拥挤场景回退后额外开销不超过 5%；
- 单 Session 方案相对插件多 Session 显著降低模型实例数和 RSS，同时 p95 延迟满足业务帧率。

## 7. 主要风险与应对

| 风险 | 影响 | 应对 |
|---|---|---|
| 局部坐标直接进入 Tracker 或重复旋转缩放 | 全图轨迹和 Token 错位 | 统一 R 坐标、preview scale=1、逐层变换测试 |
| 单 detector 串行处理多 tile | p95 延迟升高 | 先测净收益；必要时评估独立 detector pool，Tracker 仍单实例 |
| 为省整图拷贝而直接 crop 原始 buffer | 旋转和格式处理错误 | 通过 FrameProcess 统一取图，覆盖所有格式和旋转 |
| 差分漏掉静止新人 | 长期漏检 | 周期全量、结果年龄、首帧/场景变化回退 |
| TbD 跳过检测时未 update | 轨迹生命周期异常 | 每帧固定调用全图 Tracker update |
| LightTrack 裁切后丢失遮罩语义 | 重复人脸和 ID 抖动 | 在 tile 内应用同样的活动跟踪区域遮罩 |
| 尺度表过于乐观 | 远处新人漏检 | 分模型标定、保守低分位、周期密集校验、快速缩档 |
| mosaic 边界和 padding 产生假脸/截断脸 | 误检、重复框、五点异常 | gutter、中心归属、截断过滤、重叠覆盖、全局 NMS |
| 320 调用数增长抵消单次收益 | 总性能反而下降 | 等覆盖面积对拍、任务预算、密集场景选 640 或回退 |
| 扩展旧 C struct | 旧调用方 ABI 被破坏 | 新增版本化 Ex 配置和创建接口 |
| 单 Tracker 被误解为永不换 ID | 验收目标失真 | 分别统计跨窗切换与遮挡/关联导致的 ID switch |

## 8. 假设与边界

- 首期区域尺度学习面向固定摄像头；PTZ 和明显场景变化后回到保守全覆盖并清空尺度状态。
- 首期不修改 Token 序列化格式、特征模型、FeatureHub、render_box 协议和 split binary 协议。
- 首期所有能力默认关闭，旧整图检测路径保持行为兼容；生产切换以真实录像和真机 A/B 为依据。
- 320 为动态稀疏 ROI 的初始推荐，不是未实测前的统一生产默认值；RK3588 与 NVIDIA 可形成不同推荐配置。
- 本 PLAN 已进入实施阶段，生产性能结论仍以真实录像和真机实验为准。

## 9. 执行记录

### 2026-12-23 核心实现

- 新增 `DetectionTilingModule`，完成 edge 固定几何、手动窗口、coarse 通道、全图 NMS、单全图 Tracker 和旋转坐标还原。
- 新增版本化 C Ex 创建接口、C 默认配置初始化函数和 C++ Create 重载；旧创建接口默认关闭切分。
- 完成亮度差分、活动 ROI 保持、周期全量、场景变化回退及重叠区二合一调度。
- 完成动态 ROI、区域尺度样本与量化缩档、mosaic 装箱、gutter、画布预算回退和独立逆变换。
- 新增 edge 几何、任务预算、重叠合并、mosaic 装箱与溢出、旋转检测、单 Tracker、Token 特征、动态 mosaic 和 C++ API 测试。
- x86 CPU 全量构建已通过；内部几何测试、C++ API 测试及新增 C API 切分测试均已通过，640 模型动态拼图与 Token 对照测试也已通过。
- 动态 ROI/mosaic 对照显示检测框和五点存在模型正常的小幅偏差，联合断言覆盖框 IoU、五点误差和特征合理区间；真实录像的召回、跟踪和特征质量门禁仍需继续评估。
- 完整 C API 回归共 37 个场景，35 个通过；67452 项断言中 67448 项通过，4 项失败均为既有活体/眼部动作用例。C++ 姿态用例和内部 FeatureHub 用例存在独立既有失败，未纳入本次切分修复范围。
- x86 CPU 共享版 InspireFace 已完成构建和安装，`HFCreateInspireFaceSessionEx` 与 `HFInitFaceDetectTileConfig` 符号均已确认导出。
- edge 独立 `build-internal` 已链接该共享版 SDK，`HAVE_INSPIREFACE_SESSION_EX` 探测为真；插件编译成功，7 项 Meson 测试全部通过。
- 使用真实人脸 JPEG 连续输入三帧，固定切分和开启动态差分、区域尺度自适应的 dynamic-mosaic 管线均正常完成；每条链路只初始化一个 ByteTrack，最终各检测到 1 张人脸，并完成 Token/Session 释放流程。
- 真实录像的召回、ID switch、长时稳定性和特征质量门禁仍需继续评估；320/640 的端到端选型及 NVIDIA、RK3588 真机 A/B 尚未执行。

### 2026-12-23 CUDA 13.2 基准与调度修复

- 测试平台：Tesla T4、驱动 595.91.07、CUDA 13.2、Pikachu 640 模型、MNN CUDA 后端；报告保存于 `build/inspireface-linux-cuda13/cuda_perf_report_final.json`。
- 最小人脸采用真实人脸 crop 合成帧，切分模式要求在三个不同位置均稳定检出；动态 mosaic 首帧全量几何与固定网格一致，因此小脸阈值沿用固定网格结果。
- 动态性能采用每个分辨率独立 Track-By-Detection Session、5 帧移动预热和 10 帧稳态统计；测试目标为 96px 人脸，每帧移动 0.5% 图宽。
- 修复差分周期全量时间戳在全量检测开始前写入的问题；8K 全量扫描耗时超过默认 2 秒周期时，旧逻辑会让下一帧再次全量。修复后从全量检测完成时间开始计算周期，相关 x86 切分单测已通过。

| 分辨率 | 不切片最小人脸 | 不切片 median / p95 | 固定网格最小人脸 | 固定网格 median / p95 | 动态首帧全量 | 动态稳态 median / p95 | 动态稳态检出 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1920×1080 | 106px | 17.20 / 22.93ms | 67px | 118.32 / 133.74ms | 136.85ms | 19.44 / 25.98ms | 10/10 |
| 2560×1600 | 140px | 18.23 / 20.24ms | 44px | 498.88 / 527.77ms | 501.03ms | 20.53 / 27.70ms | 10/10 |
| 3840×2160 | 209px | 16.50 / 24.27ms | 55px | 1069.62 / 1089.31ms | 1075.87ms | 17.37 / 25.16ms | 10/10 |
| 7680×4320 | 420px | 19.49 / 30.10ms | 63px | 2942.91 / 2964.12ms | 2985.85ms | 19.87 / 24.85ms | 10/10 |

- 固定网格为全图覆盖最坏情况，时间随 tile 数增长；动态 mosaic 稳态时间基本持平，但首帧仍需一次全量扫描。8K 动态稳态结论适用于连续视频流；若相邻帧间隔超过全量扫描耗时，仍会因周期或场景变化回到全量路径。
- 本次为合成小脸与单目标性能基线，真实多人、遮挡、噪声和 camera ISP 下的召回及 ID 指标仍需真实录像验证。
