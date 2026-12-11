# 跨服反作弊证据链

本目录提供一个无外部依赖的 C99 证据链核心，用于解决跨服转移后证据片段缺失、申诉时无法按时间线还原和本地证据可被改写的问题。模块同时包含可运行的缺口补采、篡改检测、四小时连续性和帧开销验证。

## 代码组成

- `code/anticheat/ac_evidence.h`：公共数据结构与 API。
- `code/anticheat/ac_evidence.c`：SHA-256、HMAC-SHA256、规范序列化、证据段、跨服清单、Bundle、账本和验链。
- `code/anticheat/ac_evidence_test.c`：单元测试、故障场景、四小时模拟和性能基准。
- `code/anticheat/CMakeLists.txt`：静态库与 `ac_evidence_tests` CTest 目标。
- `cmake/shared_sources.cmake`：将核心模块加入 `ioq3ded` 和客户端公共源码。

## 证据模型

每条帧证据 `AcEvRecord` 包含：

- 稳定的 `stream_id`、`player_id`，跨服务器保持不变。
- `server_id`、`frame_index`、全局 `sequence`。
- 权威时间线 `time_ns` 和本地单调时钟 `monotonic_ns`。
- 事件类型、标志和不超过 256 字节的紧凑载荷。
- 对规范编码计算的 SHA-256 `record_hash`。

记录按顺序装入 `AcEvSegment`。每个段计算：

- 段内记录哈希链 `chain_root`。
- 覆盖段头、序号范围、时间范围、前驱哈希和链根的 `segment_hash`。
- 服务端对 `segment_hash` 签发的 HMAC-SHA256 `receipt`。

跨服迁移使用 `AcEvManifest` 绑定迁移 ID、源服务器、目标服务器、全部段引用、段哈希和服务端回执。`AcEvBundle` 是“段字节流 + 清单”的可传输、可存档、可申诉容器。

所有整数和哈希均使用显式大端规范编码，不依赖结构体填充或主机字节序。

## 跨服时间线与缺口补采

采集器通过 `AcEv_Collector_RotateServer()` 切换服务器，同时保留全局序号、段序号和上一段哈希，因此跨服边界不会重置证据流。

接收方或申诉后台调用 `AcEv_Ledger_Verify()` / `AcEv_Bundle_Verify()` 后得到 `AcEvVerifyReport`：

- 逐条验证记录哈希。
- 重算段内链根和段哈希。
- 用服务端密钥验证段回执和清单回执。
- 对照清单期望的序号区间与段索引，计算缺失区间。
- 按 `(time_ns, sequence)` 排序，通过 `AcEv_Ledger_BuildTimeline()` 还原时间线。

传输丢失某个段时，报告返回缺失的 `segment_index`、序号区间和清单引用。源端可通过 `AcEv_Ledger_ExportSegment()` 或原始 Bundle 重新导出该段，目标端用 `AcEv_Ledger_AddSegmentBytes()` 幂等导入，然后重新验链。

如果采集中断造成原始记录缺失，补采数据可作为带 `AC_EV_SEGMENT_FLAG_BACKFILL` 标志的独立段进入账本。它保留原始时间和序号，并由服务端重新回执；最终清单合并普通段与补采段后，时间线仍按全局序号和时间完整闭合。该设计不需要改写已经封存并锚定的历史段。

## 本地篡改边界

哈希链使任何记录、段头或清单字段修改都会导致重算哈希不一致；服务端 HMAC 回执使持有客户端的攻击者无法在不知道服务端密钥的情况下重建可通过申诉后台验证的证据包。测试覆盖：

- 修改记录字节后解码或验链失败。
- 修改段回执后 `segment_receipts_valid` 为假并返回 `AC_EV_TAMPERED`。
- 修改 Bundle 字节后解码失败。
- 使用错误密钥验证回执失败。

需要注意安全边界：纯客户端本地存储不能防御拥有本机 root/管理员权限并能在服务端回执前拦截、替换证据的攻击者。生产部署应将段哈希实时提交给反作弊服务，由服务端 KMS/签名服务签发回执，并配合只追加日志、文件权限、安全启动或 TEE。本模块提供的是可验证的密码学证据链与缺口修复核心；网络协议和密钥管理应在引擎接入层和服务端完成。

## 性能与连续性

热路径 `AcEv_Collector_RecordFrame()` 只复制紧凑事件、分配序号并计算记录哈希；记录哈希使用栈上定长编码缓冲，不产生逐帧堆分配。段链根和段哈希在段封板时计算，可按 128 条记录摊销，也可放到低优先级线程或帧末任务。

在 AMD Ryzen 7 9700X、Ubuntu、GCC 15、CMake Release (`-O3`) 环境下，1,000,000 帧、64 字节载荷的实测结果：

| 测量模式 | Mean | P50 | P99 | P99.9 | P99.99 |
|---|---:|---:|---:|---:|---:|
| 仅记录 | 0.681 µs | 0.510 µs | 2.230 µs | 19.661 µs | - |
| 记录 + 每 128 帧封链 | 0.939 µs | 0.500 µs | 1.890 µs | 54.641 µs | 80.742 µs |

预算为每帧 `300 µs`。`--frame-check` 对 P99/P99.9/P99.99 强制执行阈值检查；原始 `max` 样本可能包含宿主调度抢占和测试计时噪声，不作为采集代码的稳态开销。

连续四小时模拟使用 60 FPS，即 `864,000` 帧、每段 64 条记录，生成 `13,500` 个段。Bundle 编码、解码和完整验证后报告记录数、段数、首尾序号和缺口计数均正确，结果为 `complete=yes`。默认 CTest 还运行 20 FPS × 4 小时的 `288,000` 帧场景。

## 构建与验证

独立构建证据模块：

```sh
cmake -S code/anticheat -B /tmp/ac-ev-build -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/ac-ev-build --parallel
ctest --test-dir /tmp/ac-ev-build --output-on-failure
```

性能和长稳模式：

```sh
/tmp/ac-ev-build/ac_evidence_tests --bench-check 1000000 64
/tmp/ac-ev-build/ac_evidence_tests --frame-check 1000000 128
/tmp/ac-ev-build/ac_evidence_tests --endurance 864000 64
```

从 ioquake3 根 CMake 构建服务端和测试目标：

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_CLIENT=OFF \
  -DBUILD_GAME_LIBRARIES=OFF \
  -DBUILD_GAME_QVMS=OFF
cmake --build build --target ioq3ded ac_evidence_tests --parallel
ctest --test-dir build --output-on-failure
```

## 需求对应关系

| 需求 | 实现与验证 |
|---|---|
| 跨服证据链完整、可按时间线还原 | 稳定流 ID、跨服段、清单绑定、`AcEv_Ledger_BuildTimeline()`；`test_cross_server_gap_repair()` |
| 每帧采集开销不超过 0.3 ms | 无逐帧堆分配的热路径和 `--frame-check`；Release P99.99 约 81 µs |
| 采集中断后可补采 | 缺口区间报告、缺段重导、幂等导入、`BACKFILL` 段；`test_interrupted_collection_backfill()` |
| 本地证据无法被静默篡改 | SHA-256 链、段哈希、HMAC 服务端回执和篡改测试 |
| 连续四小时不丢片段 | `test_four_hour_continuity()`，默认 288,000 帧，手动可跑 864,000 帧 |

## 生产接入建议

1. 在客户端帧循环的输入命令生成后调用 `AcEv_Collector_RecordFrame()`，载荷可包含输入命令摘要、视角、位置/速度增量、命中事件和反作弊检测器结果。
2. 每帧或帧末调用 `AcEv_Collector_SealIfFull()`；更理想的是由独立低优先级线程完成封链和落盘。
3. 段封板后立即将 `segment_hash` 提交给反作弊服务，服务端返回签名或 HMAC 回执；密钥只保存在服务端/KMS。
4. 跨服迁移协调器收集源服和目标服的 Manifest，通过可靠通道传输 Bundle；接收方先验证清单和段，再按缺口请求补传。
5. 申诉系统只接受验链通过且服务端回执有效的 Bundle，并输出按时间排序的事件、服务器边界、缺口修复记录和验证报告。

当前 ioquake3 上游没有现成的跨服迁移或反作弊证据服务，因此本变更交付的是可直接链接到客户端/服务端的核心库、格式、参考流程和回归测试；网络消息、服务端密钥管理和申诉 UI 需要按上述接口在产品服务中继续接入。
