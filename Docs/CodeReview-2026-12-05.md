# 全项目 Code Review — 2026-12-05

## 范围与结论

基线：ComposableCameraSystem `ac213d4b036a33bb81692fd72f43be0b10d7a698`，初始工作树干净。项目根 `C:/Users/Sulley/Documents/Unreal Projects/UE5_6`，uproject EngineAssociation=5.6；只读引擎参考为本机 UE_5.6。未审查 UE5.7 副本或生成输出。

结论：两层架构合理；主要缺口集中在外围生命周期、反射缓存失效、共享 DAG 遍历，以及初始化与运行时更新的边界。发现 9 项新问题（4 P1、5 P2），复核 1 项历史开放 P1 条件性风险。另有两项语义待定，不计入缺陷总数。没有证据支持“整个项目不存在内存问题/UB”。

这是风险导向静态审查：全目录盘点与危险模式搜索，重点调用链深读，候选回查消费者和 BugLog，关键项独立交叉复核。不是每一行、每个函数的穷尽证明。未启动 Editor，未编译或运行 UE 自动化、ASan、真实 GC 或性能采样。数量模型不是 UE 测量。

| 源码范围 | h/cpp/cs 文件 | 行数（含注释、空行） | Tests 目录文件 |
|---|---:|---:|---:|
| ComposableCameraSystem Runtime | 307 | 73,901 | 25 |
| ComposableCameraSystemEditor | 263 | 67,523 | 34 |
| ComposableCameraSystemUncookedOnly | 25 | 6,864 | 0 |
| 宿主 Source | 91 | 5,975 | 0 |
| Private_ComponentCameraSystem_v5.6 | 109 | 16,091 | 未单独统计 |
| 合计 | 795 | 170,354 | 不等于测试用例数 |

Binary Content、Blueprint 资产实际连线、材质、项目 cook 与打包结果不在本次静态证明范围。旧插件有源码，不能忽略；其缺陷是否进入发布包取决于最终启用和调用情况。

## 具体发现：按优先级

以下发现保留原审查基线，位置以基线源码为准。路径相对本插件根；`../Private_ComponentCameraSystem_v5.6` 指相邻旧插件。用户要求修改后，R01～R10 已有对应源码修改及 13 项新自动化，均待 IDE 编译/执行；实际文件、测试名称、覆盖边界见 [BugLog 修复追记](BugLog.md#2026-12-05-修复追记--已落源码ide-验证待完成)。R08 只保证不误 Pop 同名替换 Director，不承诺完整 Sequencer restore 隔离；R09 只消除节点顶层 pose/rotation 临时数组分配。

### R01 [P1] Blueprint 重编译后继续使用已失效的反射缓存

- 位置：`Source/ComposableCameraSystem/Private/Nodes/ComposableCameraCameraNodeBase.cpp:456`；缓存定义 85–101，保存 BackingProperty/FieldOffset 548–549，消费 583–600、646–665、696。
- 触发：自定义 Blueprint CameraNode 声明并使用 Object/Struct 等输入 pin；运行一次建立缓存；退出 PIE，保留该输入名和类型、增删其他 Blueprint 字段并编译；同一 Editor 会话再次激活。
- 根因：全局 GPinBindingCache 用裸 UClass* 作键，永久保存 FProperty* 与偏移，没有编译/重实例化失效协议。类地址不变不保证字段地址和布局不变。
- 引擎证据：BlueprintCompilationManager.cpp:1382/1447 仍对原 GeneratedClass 编译；KismetReinstanceUtilities.cpp:2098 复制旧类至 REINST；KismetCompiler.cpp:631–752 清空并重建原类属性。旧属性可以被释放，TSharedRef 只保活缓存表。
- 后果：复杂 pin 解引用失效 FProperty；简单 pin 按旧偏移写字段。可能释放后访问或对象内容破坏，不只是缓存泄漏。
- 建议：建立 compile/reinstance 失效协议，涵盖子类与原生 reload；按当前类布局重建缓存。清理时还要处理已持有表引用的调用者。
- 回归规范：`Manual.PinBindings.BlueprintRecompileInvalidatesLayout`。分别改 Object/Struct 类型、删除字段、增加字段；重启 Editor 正控，同会话重编译回归。自动化缺口：缺少可变字段且覆写 GetPinDeclarations 的 Blueprint fixture，需 Editor 编译/重实例化集成夹具，不能用 native CDO 测试替代。

### R02 [P1] Mesh Layer 退出回调使外层状态引用失效

- 位置：`Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp:749`，回调后 770–773；外层 528–529；清理入口 446–455。
- 触发：玩家进入 CameraType Mesh Layer；外部控制器绑定该相机 OnDestroyed，在回调中调用同一玩家的 ClearMeshLayers；走出 Layer，退出使用 cut，且无其他快照保留该相机。
- 调用链：UpdatePlayerLayers 持有 PlayerStates 元素和 ActiveLayers 元素引用 → ExitLayer → PopCameraContext → ContextStack 先移除 Context，再 Retire/DestroyAll → 同步 OnDestroyed → ClearMeshLayers → Reset ActiveLayers、RemoveAtSwap PlayerStates → 返回旧 ExitLayer/UpdatePlayerLayers。
- 后果：770–773 继续操作寿命已结束的 LayerState，529 再通过失效 State 删除元素。ActiveLayers 有 inline allocator；即使容量/地址未释放，对已析构元素的使用仍不安全。无需在节点 Tick/Initialize 内执行被禁止的控制操作。
- 建议：退出前先摘除本次状态，外部回调后按稳定 owner/instance 身份重查；或统一延迟该 subsystem 的重入写操作。仅把循环改成倒序无效。
- 回归规范：`Manual.Mesh.ExitDestroyedCallbackClearsOwner`。单层 cut、嵌套层、回调重新进入新 Layer、正常过渡四组。自动化缺口：需要真实世界、Mesh membership、外部 Destroyed handler 的集成夹具；现有几何/query 测试不能验证该同步回调链。

### R03 [P1] 旧插件 latent lambda 捕获已经退出的局部变量

- 位置：`../Private_ComponentCameraSystem_v5.6/Source/ComponentCameraSystem/Public/Utils/ECameraLibrary.h:621`。
- 触发：调用 SetPropertyByName，Duration > 0；函数返回，稍后正常完成或中断。
- 根因：lambda 捕获 `&Action`；Action 是本次 thunk 的局部指针变量，栈帧退出即结束寿命。ESetPropertyLatentAction.h:301 的完成广播再读取该变量。
- 后果：确定的悬垂引用访问/UB；静态 ActionList 本身的引用不是此处根因。
- 建议：捕获任务指针值，并与下一项统一设计注销协议。
- 回归规范：`Manual.LegacyLatent.CompletionAfterCallerReturns`。延迟完成和主动中断均应移除准确实例；重复启动不得误删其他任务。自动化缺口：现有 CCS 测试不依赖旧插件，需旧模块自己的 Blueprint latent fixture；纯 C++ 直接构造 Action 绕过出错 thunk，不能算覆盖。

### R04 [P1] 旧插件全局 latent 列表保留已销毁任务

- 位置：`../Private_ComponentCameraSystem_v5.6/Source/ComponentCameraSystem/Public/Utils/ECameraLibrary.h:613`；`../Private_ComponentCameraSystem_v5.6/Source/ComponentCameraSystem/Public/Utils/ESetPropertyLatentAction.h:114`。
- 触发：Duration 结束前销毁 CallbackTarget，或结束世界；引擎删除 latent action；之后另一调用者再次执行 SetPropertyByName。
- 根因：静态列表只在 UpdateOperation 的完成/显式中断广播时注销。析构没有注销，也未覆盖 NotifyObjectDestroyed/NotifyActionAborted。UE5.6 LatentActionManager.cpp:248–249、世界销毁路径可直接 delete。
- 后果：FindByPredicate 对旧任务指针调用 IsSameProperty，heap use-after-free。此问题独立于 R03。
- 建议：统一 exactly-once 注销；正常完成、主动取消、CallbackTarget 销毁、World teardown 都走同一所有权收尾路径。尽量避免跨 World 的裸指针全局 registry。
- 回归规范：`Manual.LegacyLatent.OwnerDestroyedUnregistersAction`。销毁调用者后再次启动，重复 PIE，世界销毁后新 World；均不得访问旧任务。夹具缺口同 R03，需真实 LatentActionManager 生命周期验证。

### R05 [P2] GC 对共享 DAG 按普通树遍历，访问次数指数增长

- 位置：`Source/ComposableCameraSystem/Private/Core/ComposableCameraEvaluationTree.cpp:989`、995–998。
- 触发：反复 Push/Pop 同一模式，进出均使用尚未完成的长过渡。Push 捕获旧 A；Pop 的新 A 根同时通过 target 与 source 快照引用旧 A。
- 根因：AddTreeReferencedObjects 没有 visited/memoization。Prune 已修去重，ARO 仍重复展开共享路径。
- 不落盘模型：1/4/10/20 轮，唯一节点 6/21/51/101；递归访问 7/91/6,139/6,291,451。T(n)=2T(n−1)+5，T(0)=1。每个 wrapper 还反射扫描 Pose。这不是 UE 耗时测量。
- 后果：GC 时间失控；不是已证实的内存泄漏或 UB。
- 建议：GC 遍历显式去重，兼容 collector/并行 GC；不能直接照搬游戏线程 prune 的全局可变标记。
- 回归规范：`Manual.EvaluationDAG.GCVisitsScaleWithUniqueNodes`。计数 collector 证明访问随唯一节点增长，同时核对全部 UObject/缓存 Pose 引用仍被提交。自动化缺口：当前树测试没有该计数 collector；完整正确性还需真实 GC 与并行收集验证。

### R06 [P2] 旧 Sequencer 每帧重播内部变量初值

- 位置：`Source/ComposableCameraSystem/Private/LevelSequence/ComposableCameraLevelSequenceComponent.cpp:342`；`Private/DataAssets/ComposableCameraTypeAsset.cpp:1328–1342`。
- 触发：legacy LevelSequenceComponent 使用 Start 链读写内部 Counter，初值 0，每帧 Counter=Counter+1。
- 根因：EvaluateOnce 每帧调用激活期 ApplyParameterBlock；该函数同时重播所有 InternalVariables 初值。运行时输入更新错误地复用了初始化 API。
- 后果：Counter 每帧回到 1，不能累计；与 gameplay 行为不同。legacy 路径明确跳过 compute chain，本项不声称其 BeginPlay compute 值被重置。
- 建议：初始化默认值与刷新 exposed inputs 分开。新 CameraInstance 的 ApplyInputs 只更新 exposed 参数/变量，可作为一致性参考。
- 回归规范：`Manual.LegacySequencer.PreservesInternalVariableState`。连续三帧应为 1/2/3，动画输入仍每帧变化；重建 evaluator 时才重置。自动化缺口：需 legacy component 与 Start Set-variable 执行链集成 fixture，不能只测试 ApplyParameterBlock 单次调用。

### R07 [P2] K2 动态参数名与固定 pin 名冲突

- 位置：`Source/ComposableCameraSystemUncookedOnly/Private/K2Node_ActivateComposableCamera.cpp:1034–1061`、1185、1288；删除路径 994–1000。
- 同类消费者：K2Node_AddCameraPatch.cpp:865–893/1046；K2Node_ActivateComposableCameraFromDataTable.cpp:1015–1041。
- 触发：资产 Int32 exposed variable 命名 PlayerIndex，在 Activate Camera 上添加 override pin，给固定与动态同名 pin 不同值/连线。
- 根因：CreatedPinNames 只排除动态名称之间重名；创建、ExpandNode、删除均使用未隔离的 FName。UE EdGraphNode.cpp:374–408 允许同名 pin，FindPin 返回首项。
- 后果：编译把固定 PlayerIndex 读作相机参数或搬走其线；真正动态 pin 被忽略。删除 override/切换资产后重建，还可能把新建固定 pin 当作动态 pin 删除。
- 建议：内部动态 pin 身份独立于显示参数名，并保存映射；三个节点共用逻辑。至少先拒绝保留名并报告资产错误。
- 回归规范：`Manual.K2.DynamicPins.StaticNameCollision`。PlayerIndex/ContextName/ReturnValue/execute，覆盖创建、编译、重建、删除 override、换资产。自动化缺口：UncookedOnly 无 Tests 目录，Editor 测试未覆盖这些 K2 动态节点的完整编译扩展；需要 Editor/Kismet 集成 fixture。

### R08 [P2] 旧 Cutscene Action 清理同名的新 Context

- 位置：`Source/ComposableCameraSystem/Private/AsyncActions/AsyncPlayCutsceneSequence.cpp:215–218`；创建 92–97。
- 触发：Action A 启动 Cutscene；外部 Pop 打断 Context；Action B 新建同名 Context；A 随后自然结束或 Stop。
- 根因：Action 只保存 ContextName，不保存 Director 实例/所有权。CleanUp 按名字 Pop，核心已经区分的新旧 Director 又被外围合并。
- 后果：A 删除 B 的 Context/相机。
- 建议：清理按实例身份匹配，或使用独占 temporary Context；重叠是否允许需明确。单纯检查 Context 是否存在无效。
- 回归规范：`Manual.Cutscene.OldActionCannotPopReplacementContext`。显式中断后同名替换、自然结束、正常单次播放。自动化缺口：没有 Async cutscene 的 SequencePlayer/Context 集成 fixture，需同时推进真实播放完成事件。

### R09 [P2] Mixing 每帧创建临时堆数组

- 位置：`Source/ComposableCameraSystem/Private/Nodes/ComposableCameraMixingCameraNode.cpp:47–56`、251、276–277。
- 触发：非空 Mixing 相机每帧运行；Rotation/Both 还创建 Rotations。
- 根因：局部 Poses 每帧 Add，局部 Rotations 每帧 SetNum，离开函数后释放；weights 委托按值返回数组也没有复用约定。
- 后果：明确违反项目热路径分配约束；未测量实际帧时间，不能称已实测卡顿或泄漏。
- 建议：初始化时按子相机数预分配并复用；明确权重提供者的缓冲所有权。重入情况下不可无保护地共用 scratch。
- 回归规范：`Manual.Mixing.SteadyStateAllocationBudget`。预热后固定子相机数量与常量权重，Insights/allocator 计数，校验位置/旋转结果不变。测试阻碍：未采集 UE 分配轨迹，普通值断言不能证明无分配。

### R10 [P1，历史开放、条件性] POD 原生 Struct 内嵌对象引用绕过 GC

- 位置：`Source/ComposableCameraSystem/Public/Nodes/ComposableCameraNodePinTypes.h:560`。对应 BugLog CR-M6。
- 触发前提：第三方/遗留 native USTRUCT 满足 POD，包含原始 UPROPERTY UObject/Actor 指针，经 generic Struct pin 写入 raw Storage。
- 根因：STRUCT_IsPlainOldData 只证明 C++ 复制特性，不证明没有 GC 引用；DataBlock ARO 跟踪顶层引用与类型化 StructSlots，不扫描 raw Struct 的内部对象。
- 后果：普通 UObject 可能失去保活，强制销毁 Actor 后 raw payload 可重新传播悬垂引用。没有证明当前内置节点已产生该 payload。
- 建议：raw transport 分类同时排除反射引用/自定义 ARO；需要跟踪的 Struct 使用类型化槽。项目 TObjectPtr 约定降低内置代码触发率，不等于扩展入口安全。
- 回归规范沿用 `RuntimeDataBlock.PodStructWithObjectReferenceUsesTrackedStorage`。需要 native UHT fixture、真实 GC；检查普通 UObject 保活、Actor 销毁后清空、纯数值 POD 正控。

## 整体架构设计

合理之处：Context Stack 管模式，Evaluation Tree 管镜头混合；Transition 输入/输出 Pose；节点通过数据资产组合。快照 DAG 避免重新进入来源 Director，shared lifetime token 使相机销毁与最后叶所有者一致。12/02 的局部 shared owner、按实例身份写回、Patch 固定批次/先移除后销毁在当前代码中存在，未重复报告旧 M1/M2/M3。

主要架构缺口：

1. 所有权协议没有贯穿外围系统。核心按 Director 实例，Async 按名称；核心保护销毁重入，Mesh 仍跨回调持有数组元素引用。
2. DAG 替代树后，各遍历升级不完整。Evaluate/Prune 的去重不自动保护 ARO。
3. 初始化与运行时输入更新缺少独立 API，导致 legacy Sequencer 重置状态。
4. 反射类型有编辑器生命周期，缓存却按进程生命周期设计。
5. 类型编解码、K2 动态 pin 逻辑多处复制，校验很容易只修其中一条入口。

优先建议：先修实例身份/回调边界和失效缓存；再统一输入更新与 K2 pin 身份；最后基于 profiler 收紧热路径。无须整体推倒现有两层架构。

## 各模块设计与覆盖

| 模块/子系统 | 审查深度 | 判断与剩余边界 |
|---|---|---|
| Runtime Core、Context、Tree、Director、PCM | 生命周期与主要调用链深读 | 分层清楚；需统一 DAG ARO 与外围实例身份 |
| DataBlock、ParameterBlock、TypeAsset、NodeBase | typed access、ARO、构造与应用链深读 | 顶层引用权威槽、shape/size 校验已增强；反射缓存、POD 引用分类仍有缺口 |
| Action、Modifier、Patch、Transitions | manager/销毁/回调深读；具体数学抽查 | PCM modifier 与 camera value overlay 不应混淆；未证明每个数学分支正确 |
| Nodes、Compute、Math、Interpolator、Shot | 清单/危险模式扫描，高风险节点深读 | 组件化合理；Mixing 分配明确；solver 全分支未穷尽 |
| LevelSequence、MovieScene | legacy/new input pipeline 深读，其他路径抽查 | 输入更新应共享契约；不等于所有 subframe/cut reconciliation 已验证 |
| Mesh Runtime | 进入/退出 ownership 深读，query/几何抽查 | 独占 temporary Context 合理，状态引用跨回调不安全 |
| Editor Graph/Toolkit/模块注册 | 双向同步与 teardown 主路径深读 | Asset 持久化、Graph 编辑态与分阶段同步合理；delegate/ticker 注册解绑基本成对，未发现新的确定遗漏 |
| Editor Shot/LiveEdit/Details | session/FGCObject 深读，属性复制抽查 | weak host 与强持有 proxy 分工合理；外部 struct Details 的 owner retention 需集成验证 |
| Editor Mesh/Trace/Rewind | 线程快照、flush/join、provider 抽查 | 原生 worker 数据与 UObject 分离合理；未穷尽每个事件与线程交错 |
| UncookedOnly | Activate 深读，Patch/DataTable/其他 K2 抽查 | 模块隔离合理；重复 pin 管理扩散同名冲突 |
| 旧 ComponentCameraSystem | 全目录危险模式扫描，latent 深读 | registry 生命周期与 UE owner 脱节；未逐函数审完全部组件 |
| 宿主 Source | 模块/模板与 Combat StateTree 抽查 | 未确认新 UB；历史未初始化字段诊断仍需 IDE 复核 |

参考：本机 GameplayCameras 的 CameraEvaluationContextStack、CameraVariableTable 支持职责拆分、预计算布局等方向。未复制实现。gameplay-cameras-reference SKILL.md 与技能内旧 /sessions feedback 目录在本机未找到；已使用实际 UE5.6 源码核对引擎行为。

## 数据流与生命周期

```text
Graph 编辑态 → SyncToTypeAsset → 持久化模板/连接/GUID/执行链
激活参数 → 复制 Node → 构建 typed DataBlock → 初始化默认值/引用 → 节点 Initialize
PCM → ContextStack → Director → Tree/DAG → Camera/Nodes → Pose
                                  ↓                  ↓
                          shared leaf lifetime    pin/变量状态
Director 的 Patch → PCM Modifier → 最终 ViewInfo
退出/停用 → 停止外部世界效果；最后叶所有者释放 → Destroy；之后 GC 回收
```

必须分开：逻辑退出、停止求值、释放世界效果、Actor Destroy、UObject GC、native 容器析构。shared_ptr 保活 native wrapper 不等于自动让 UE GC 看见 UObject；TObjectPtr 在非反射容器里也仍需要 ARO。缓存 FProperty 同样不能靠表自身的 shared_ptr 延长寿命。

| 安全类别 | 本轮证据 |
|---|---|
| 栈生命周期 UB | R03 明确的引用捕获失效 |
| heap/对象生命周期访问 | R01、R02、R04；触发链已追到具体消费者，尚未 UE 实测 |
| GC 引用遗漏 | R10，有限定 native 扩展前提 |
| 无界计算成本 | R05，模型计数，不是泄漏 |
| 每帧分配 | R09，源码明确；实际成本未测 |
| 永久内存泄漏 | 未确认新的确定实例；不能据此排除 |
| 全项目无 UB | 无法作此保证；尚缺编译、运行与 sanitizer 证据 |

## 语义待定与排除项

- 既有 CR-06 仍开放：跨 Context live source 取树输出，frozen source 取 Director 最终输出；来源 Patch 是否应连续参与混合需确认。当前两个路径可见结果不同，不把它伪装成新缺陷或擅改语义。
- Float/Vector Async Curve 没有绑定 GetTickableGameObjectWorld，使用 global tick；暂停与 World time dilation 不一定影响它。若要求游戏时间，应修；若要求实时，应写清契约。未定性为泄漏。
- Mixing 子 Actor 延迟到 BeginDestroy 清理，不等于永久泄漏；PCM evaluation registry 已处理停用效果，未重复报材质恢复缺陷。
- 未实现的非 BuiltIn Spline 分支、宿主 StateTree 初始化诊断列为功能/验证边界，没有直接宣称 UB。
- 未将节点内部同步退出当前 Context 的已声明误用列为缺陷；R02 使用外部 OnDestroyed 回调。

## 验证交接

源码修改、13 项新自动化及四份设计文档已落工作树。Manual.* 仍是额外手测规范，不是通过记录。具体实现与验证缺口见 BugLog 修复追记。

关闭 Editor，在 Rider/Visual Studio 完整编译，再运行新增 Editor/Runtime/旧插件回归。涉及头文件和反射变更，不使用 Live Coding 验收。补充手测旧 Blueprint 保存/加载迁移、真实 GC、Cutscene 外部替换与 Sequencer restore，及 Mixing Insights 分配采样。未运行编译、UE 自动化或性能工具，不能宣布无 UB 或回归已通过。
