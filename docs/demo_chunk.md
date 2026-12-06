# DCHUNK：ioq3 录像的分块压缩、版本标记与随机访问索引

针对原始 demo（`demos/demoXXXX.dm_<protocol>`）单条扁平消息流、文件可达数 GB、
且只能按同版本顺序回放的问题，新增了一套自描述的**分块压缩容器 DCHUNK**
（magic `Q3DC`）。它把原有 demo 字节流原样切分到多个独立压缩块中，
文件尾部保存「块 — 起始帧 — 压缩参数 — 校验值」索引，读取时按索引二分
定位块并只解压目标块。

- 核心实现：`code/qcommon/demo_chunk.h`、`code/qcommon/demo_chunk.c`
  （纯 C99 + zlib，无引擎依赖；IO 经 `dchunk_io_t` 虚表注入）
- 引擎接入：`code/client/cl_main.c`、`code/client/client.h`
  （录制/回放自动走 DCHUNK；旧格式 demo 与旧路径完全保留）
- 独立工具与验收测试：`code/tools/demo_chunk/dchunk_tool.c`、
  `code/tools/demo_chunk/run_tests.sh`

## 1. 文件布局（所有多字节整数小端）

```
+-----------------------+
| File Header (32B 定长 + TLV 扩展区) |
+-----------------------+
| Chunk 0: ChunkHeader(32B) + payload |
| Chunk 1: ChunkHeader(32B) + payload |
| ...                                  |
+-----------------------+
| Index Block: IndexHeader(24B) + N * entryStride |
+-----------------------+
| Trailer (24B, 位于 EOF)              |
+-----------------------+
```

### 文件头

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | magic | `Q3DC` |
| 4 | 2 | formatVersion | 当前为 1；更高版本仍按前缀布局尝试读取并置 future 标志 |
| 6 | 2 | headerSize | 整个文件头长度（定长 32 + TLV），读取方据此跳过未知头部 |
| 8 | 4 | flags | 保留 |
| 12 | 4 | headerCrc32 | 对整个文件头（该字段先置 0）的 CRC-32 |
| 16 | 4 | protocol | 游戏协议标记（如 71 / 68），即内层 demo 的协议版本 |
| 20 | 4 | targetChunkBytes | 每块未压缩目标大小（默认 1 MiB） |
| 24 | 2 | compMethod | `0=NONE`，`1=ZLIB` |
| 26 | 2 | compLevel | zlib 级别 0..9（默认 6） |
| 28 | 4 | tlvLength | TLV 区字节数 |
| 32 | .. | TLV | 连续 `[u16 tag][u16 len][value]` |

TLV 已知标签：`1=game`(字符串)、`2=created`(u64 时间戳)、
`3=generator`、`4=note`。**未知标签一律跳过**，因此新版本增字段、
旧版本删字段都不会破坏读取。

### 块（Chunk）

每个块承载一段**与旧 demo 完全相同的字节流**
（连续的 `[seq:i32][len:i32][data]` 记录，末尾 `[-1][-1]` 结束标记）。
块头 32 字节：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 4 | chunkMagic `DCHK` |
| 4 | 4 | chunkId（从 0 连续） |
| 8 | 4 | flags |
| 12 | 4 | startFrame（块内第一条记录的 `serverMessageSequence`） |
| 16 | 4 | uncompressedSize |
| 20 | 4 | compressedSize |
| 24 | 2 | compMethod |
| 26 | 2 | compLevel |
| 28 | 4 | crc32（对解压后 payload 的 CRC-32） |

块 payload 是独立 zlib 流（或原始字节），**不依赖任何其它块**即可解压。

### 索引（核心结构）

索引块头：magic `Q3IX`、indexVersion、`entrySize`（磁盘步长，v1=48）、
entryCount、entries 的 CRC-32。每条索引项解码为：

```c
typedef struct dchunk_index_entry_s {
    uint64_t offset;             // 块头在文件中的偏移（块定位）
    uint32_t chunkId;
    uint32_t startFrame;        // 起始帧
    uint32_t uncompressedSize;
    uint32_t compressedSize;
    uint16_t compMethod;        // 压缩参数
    uint16_t compLevel;
    uint32_t crc32;             // 校验值
    uint32_t flags;
} dchunk_index_entry_t;
```

磁盘上索引项采用**前缀稳定布局**：基础字段占前 44 字节，v1 步长 48
（12 字节保留）。读取时按索引头声明的 `entrySize` 跨步：
更大的步长（未来加字段）只多读尾部，44 字节的基础步长（字段被删）
也能正常解析。索引在打开时一次性读入内存并按 `startFrame` 排序。

### 尾标记（Trailer，24B）

magic `Q3EN`、version、flags、`indexOffset`(u64)、`indexSize`(u32)、
trailerCrc32（覆盖前 20 字节）。录制正常结束时写入；它是索引的定位锚点。

## 2. 随机访问流程与性能

`DChunk_SeekFrame(reader, frame)`：

1. 在内存索引中对 `startFrame` 二分，取最后一个 `<= frame` 的块
   （O(log N)，N≈1GB/1MiB≈1029 时约 10 次比较）；
2. 按 `entry.offset` 一次 `FS_Seek`/`fseek` 定位块头，读 32B 块头并与
   索引核对 id/尺寸/压缩参数；
3. 读入压缩 payload，独立 zlib 解压，校验 CRC-32；
4. 在解压出的块内按 8B 记录头向前走到第一条 `seq >= frame` 的记录边界，
   之后 `DChunk_Read` 即从该记录开始提供与旧格式一致的字节流。

每次 seek 的磁盘/解压工作量上限是一个块（默认 1 MiB 原始数据），
与录像总大小无关。本机实测（`dchunk_tool perf`，1 GiB 合成录像、
1029 块、200 次随机 seek，含 seek+读块+解压 1MiB+CRC+帧遍历）：

```
open_index_ms=0.126
seek avg_ms=3.694 p95_ms=3.807 max_ms=4.206 gate_200ms=PASS
```

即 1 GB 录像随机 seek 最大约 4.2 ms，相对 200 ms 门槛有 ~47 倍余量。
顺序全量校验 1 GB（262,141 条记录、1029 块）约 3.9 s。

## 3. 边界行为（`selftest` 逐条覆盖）

| 边界 | 构造方式 | 期望行为 |
|---|---|---|
| 块损坏 | 翻转某中间块压缩 payload 的 1 字节 | 该块解压失败或 CRC 不符 → `DCHUNK_ERR_CORRUPT(-4)`；`SeekIndex/SeekFrame` 报错，回放侧打印警告并正常结束本局回放 |
| 索引损坏 | 翻转索引项字节使索引 CRC 失败 | 打开时丢弃索引，自动**扫描块链**重建完整前缀，置 `RECOVERED`，仍可随机访问 |
| 块缺失 | 合法索引中把某块 offset 改成 64 GiB | 定位后读不到块头 → `DCHUNK_ERR_MISSING(-5)`；帧 seek 同样返回 MISSING |
| 跨版本字段增 | 手工构造 format/index version=2、未知 TLV tag、64B 索引步长（尾部新字段） | 读取成功，置 `FUTURE_VERSION`，跳过未知 TLV、按 64B 跨步解析，seek 到帧 5010 精确命中 |
| 跨版本字段删 | 构造无 TLV 文件头、44B 基础索引步长（无保留字段） | 读取成功，按 44B 跨步，seek 正常 |
| 末块不完整（payload 截断） | 把文件截到最后一块 payload 的一半（索引/trailer 一并丢失） | 扫描恢复出 N-1 个完整块，置 `RECOVERED | LAST_INCOMPLETE`；完整前缀可 seek、可播放 |
| 末块不完整（块头截断） | 只保留最后一块块头前 10 字节 | 同上，检测到不完整尾块并排除 |
| 新旧格式互通 | DCHUNK 解包字节流与原始 legacy demo 逐字节一致 | `unpack` 输出与原 `.dm` `memcmp` 完全相同；引擎对非 `Q3DC` 文件仍走原 `FS_Read` 路径 |

引擎回放遇到块错误时，`CL_ReadDemoMessage` 会输出
`Demo chunk error: ...` / `Demo file was truncated or a chunk is unreadable`
并调用 `CL_DemoCompleted()` 走正常的 demo 结束/下一个 demo 流程，
不会崩溃或无限循环。

## 4. 引擎集成与使用

- 录制：`record [name]` 打开 `demos/<name>.dm_<protocol>` 后，默认写入
  DCHUNK 容器（内层仍是完整的 gamestate/configstring/baseline 与网络消息
  记录，协议标记写入文件头）。`stoprecord` 写终止符并生成索引/trailer。
- 回放：`demo <name>` 打开文件后先读 4 字节魔数：
  - `Q3DC` → `CL_DemoAttachReader()` 建立索引 reader，
    `CL_ReadDemoMessage()` 改从解压块流读记录；
  - 其它（所有历史 demo）→ 回退原始 `FS_Read` 路径，行为不变。
- 断连/退出：`CL_Disconnect()` 在关闭文件前 detach reader；
  录制中被断连时 `CL_Disconnect` 会先调用 `CL_StopRecord_f()`
  正常收尾索引；异常退出留下的无索引文件可被扫描恢复。

新增 cvar（均 `CVAR_ARCHIVE`）：

| cvar | 默认 | 含义 |
|---|---|---|
| `cl_demoChunked` | `1` | 1=录制使用 DCHUNK 分块压缩；0=旧扁平格式 |
| `cl_demoChunkKb` | `1024` | 每块未压缩目标大小 KiB（引擎内钳制 64..16384） |
| `cl_demoChunkLevel` | `6` | zlib 级别 0..9 |

新增命令：`demo_chunkinfo`（播放 DCHUNK 时打印块数、步长、版本、
帧范围、seek/解压统计）。

## 5. 工具与验收

```bash
# 一键：编译工具 + 37 项功能/边界检查 + 生成 1GiB 夹具并跑 200 次 seek
code/tools/demo_chunk/run_tests.sh

# 快速边界自测（不跑 GB 级性能阶段）
DCHUNK_SKIP_PERF=1 code/tools/demo_chunk/run_tests.sh

# 或手动
gcc -std=c99 -Wall -Wextra -O2 -Icode/qcommon \
    code/tools/demo_chunk/dchunk_tool.c code/qcommon/demo_chunk.c \
    -lz -o /tmp/dchunk_tool
/tmp/dchunk_tool selftest
/tmp/dchunk_tool gen /tmp/perf.q3dc 1024
/tmp/dchunk_tool perf /tmp/perf.q3dc 200
/tmp/dchunk_tool info /tmp/perf.q3dc
/tmp/dchunk_tool verify /tmp/perf.q3dc
/tmp/dchunk_tool seek /tmp/perf.q3dc 130000
/tmp/dchunk_tool pack  old.dm_71 new.q3dc
/tmp/dchunk_tool unpack new.q3dc restored.dm_71
```

`dchunk_tool selftest` 的退出码即验收结果（0 全过）；`perf` 在
`max_ms > 200` 时返回 2。

## 6. 设计取舍

- **索引放文件尾**：录制是流式追加，写文件时不可能预知索引；尾索引 +
  trailer 是 ZIP 中央目录式做法，打开时一次读入，seek 只做内存二分。
- **块大小 1 MiB 原始**：把单次 seek 的解压/读盘量限制在毫秒级，
  同时 1 GB 仅约 1000 个索引项（索引 ~48 KB），解析可忽略。
- **校验值用解压后 CRC-32**：zlib 自身的 Adler-32 已校验解压完整性，
  额外 CRC 让「块损坏」能被明确归类为 `CORRUPT` 并支持未来换压缩算法。
- **容器版本与游戏协议解耦**：DCHUNK 的版本化/TLV 解决容器字段演进；
  内层消息仍由 ioq3 既有的协议号与 `demo_protocols` 多版本回退机制处理。
