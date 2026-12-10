# 昵称过滤组件（NickFilter）验收记录

- 任务 UID：76664（ioquake3 `RobertaWilde/ioq3`，基线 `a9db5c95`）
- 环境：Ubuntu 26.04.1 LTS，GCC 15.2.0，CMake 4.2.3，Ninja，16 核
- 验收时间：2026-12-10（Asia/Shanghai）
- 一键脚本：`tests/run_nick_filter_checks.sh`（退出码 0）

## 交付物

| 文件 | 作用 |
| --- | --- |
| `code/qcommon/nick_filter.h` | 组件公开 API、判定枚举、标志位、硬上限与 `nick_result_t` |
| `code/qcommon/nick_filter.c` | 严格 UTF-8 解码、全角/半角折叠、形近字映射、零宽/控制字符识别、长度门禁、固定规则集与 O(1) 首字节分组匹配；纯函数、无堆分配、无可变全局状态 |
| `code/game/g_client.c` | 登录/用户信息主链路接入：新增 `ClientSanitizeName()`，`ClientUserinfoChanged()` 改调该入口；拒绝时写服务器日志、向客户端下发 `print` 并把 `pers.netname` 置为 `UnnamedPlayer` |
| `cmake/basegame.cmake` | 把 `nick_filter.c` 加入 `GAME_SOURCES`（原生 `qagame.so` 与 q3lcc `qagame.qvm` 均编译通过） |
| `CMakeLists.txt` | 新增 `BUILD_TESTS` 选项并在开启时 `add_subdirectory(tests)` |
| `tests/nick_filter_test.c` | 功能/对抗/模糊/边界/登录管线/1000 线程并发套件（252,437 项检查） |
| `tests/nick_filter_bench.c` | 与基线 `ClientCleanName` 的开销对比基准，支持 `--check` |
| `tests/client_clean_name_baseline.c` / `.h` | 基线提交 `g_client.c` 中 `ClientCleanName` 的逐行忠实副本（仅替换引擎辅助宏/函数） |
| `tests/CMakeLists.txt`、`tests/run_nick_filter_checks.sh` | CTest 目标与一键验收脚本 |
| `docs/nick-filter.md` | 组件设计、策略、内存契约、线程模型与复现命令 |

## 需求映射与证据

### 1. 全角/半角判定正确

`TestFullWidthHalfWidth` 断言半角与全角输入得到同一判定与同一规范化骨架：

- `admin` ↔ `ａｄｍｉｎ`（U+FF41..FF4E）→ `IMPERSONATION`，骨架 `admin`，命中规则 `admin`，置 `NICK_FLAG_FULLWIDTH`。
- `ADMIN` ↔ `ＡＤＭＩＮ`（U+FF21/FF24/FF2D/FF29/FF2E）→ 拒绝。
- `gm` ↔ `ＧＭ`（U+FF27/FF2D）、`root` ↔ `Ｒｏｏｔ`、`ops` ↔ `ｏｐｓ` → 拒绝并命中对应规则。
- 全角数字/`@` 经二级折叠：`＠ｄｍｉｎ` → `admin`、`ｒ００ｔ` → `root`。
- 全角空格 `U+3000` 前导的 `　管理员` → 命中 `管理员`。
- 良性全角 `Ｇａｍｅｒ` → `ACCEPT`，骨架 `gamer`（无误伤）。

### 2. 形近字符判定正确

`TestHomoglyphs` 覆盖：

- 西里尔形近：`Аdmin`（U+0410）→ `admin`；全西里尔 `адмін`（U+0430/0434/043C/0456/043D）→ `admin`；`Rοοt`（希腊 ο U+03BF）→ `root`。
- 拉丁扩展/变音：`Müller`、`àdmîn` 类折叠表（含 Ā/ē/ī/ō/ū、š/ž/ř、İ/ı、ğ 等）。
- 数字/符号 leet：`adm1n`→`admin`、`r00t`→`root`、`0ps`→`ops`、`@dmin`→`admin`。
- CJK 形近/繁简：`菅理员`（菅 U+83C5→管）、`管埋员`（埋 U+57CB→理）、`宫方`（宫 U+5BAB→官）、`板主`（板 U+677F→版）、`栽判`（栽 U+683D→裁）、`容服`（容 U+5BB9→客）、`系統管理員`→`系统管理员`、`運營`→`运营`。
- 引擎颜色码绕过：`^1admin`、`^0Admin` 去掉 `^x` 颜色序列后仍判 `admin`（置 `NICK_FLAG_COLOR`）；`^1Fox` 正常放行。
- 精度反向用例：`adminfan`、`myadmin`、`AdminBot`、`rootkit`、`modder`、`player1` 等包含子串但非整名命中的输入一律 `ACCEPT`；西里尔 `Москва` 折叠为 `mockba` 且不撞规则，放行。

### 3. 零宽字符判定正确

`TestZeroWidth` 对 33 个不可见/格式码位逐一构造 `a<cp>b`（含 U+200B/C/D/E/F、U+2028/2029、U+202A..202E 双向控制、U+2060..2064、U+2066..2069 隔离符、U+FEFF BOM、U+FFA0、U+FFF9..FFFB、U+115F/U+1160/U+180E/U+3164、标签区 U+E0001/U+E0021/U+E007F）断言返回 `NICK_VERDICT_INVISIBLE_CHAR` 且置 `NICK_FLAG_ZERO_WIDTH`；另测 `adm​in`、`admin​`、`﻿admin`、`a‮b`、`a‌‍b` 等组合样本。

策略上零宽/格式字符直接拒绝（这类字符在合法昵称中没有用途，且是经典绕过载体），拒绝码与标志位可观测。

### 4. 超长昵称判定正确

`TestOverlong` 以引擎常量 `MAX_NAME_LENGTH=32` 为界：

- 恰好 32 个 ASCII `a` → `ACCEPT`，`codepoints==32`；33 个 → `TOO_LONG`。
- 32 个 CJK（U+4E00，96 字节）→ `ACCEPT`；33 个（99 字节）→ `TOO_LONG`。
- 60/100 字符 ASCII、200 字节显式长度输入 → `TOO_LONG`；超过 `NICKFILTER_MAX_INPUT_BYTES=128` 的输入在扫描前直接拒绝，工作量有界。

### 5. 对抗样本与控制字符：不崩溃、不越界、拒绝可观测

- `TestControlChars`：C0 每个字节 `0x00..0x1F`（含显式长度下的内嵌 NUL）、`DEL 0x7F`、C1 全部码位 `U+0080..U+009F` 的合法 UTF-8 序列、ANSI 转义 `\x1b[31m...` 均返回 `CONTROL_CHAR`。
- `TestInvalidUtf8`：15 个畸形样本（裸 lead/continuation、超长编码 `C0 80`/`E0 80 80`/`F0 80 80 80`、代理项 `ED A0 80`、超 U+10FFFF `F4 90 80 80`、截断序列、合法前缀+坏字节）全部返回 `INVALID_UTF8`。
- `TestFuzzRobustness`：确定性 xorshift 生成 50,000 个长度 0..96、字节分布偏向 lead/continuation/控制字符的随机串，经 `NickFilter_Check` 与 `NickFilter_Canonicalize`（含 8 字节小缓冲）处理；断言返回码在枚举范围内、结果字段自洽。
- `TestApiBounds`：NULL 入参/NULL result、零长度、`Canonicalize` 的 snprintf 语义与 1/2/3 字节小缓冲均不越界且保证 NUL 终止；`NickFilter_VerdictString` 对全部枚举稳定非空。
- 内存安全：同一套套件在 `-fsanitize=address,undefined`（含 `detect_leaks`、`halt_on_error`）下运行通过，日志 `nick-filter-asan.log` 无任何诊断。
- 可观测拒绝：每次拒绝都有具体 `verdict` 码、`flags` 位掩码和（命中规则时）`matched_rule`；登录接入层把拒绝写入 `G_LogPrintf` 并向客户端发送 `print` 命令，同时强制占位名，保证冒名名字不进入 `pers.netname` 与排行榜。`TestLoginPipeline` 用 `netname[36]`（等同 `MAX_NETNAME`）模拟 `ClientSanitizeName` 与基线 `ClientCleanName` 的组合，断言全部攻击样本最终落为 `UnnamedPlayer`，良性样本与基线清洗结果逐字节一致；1100 字节超长 userinfo 同样被挡。

### 6. 规则集内存占用硬上限

- 规则表全部为 `static const` 定长数组：规则 ≤ 40 条 × 40 字节、折叠表 ≤ 256 项 × 8 字节、不可见集 ≤ 48 × 4 字节；`NICKFILTER_RULE_MEMORY_LIMIT = 8192`。
- `nick_filter.c` 内 `nf_memory_cap_check` 等负数组长度 typedef 在编译期强制上限；`NickFilter_ValidateRules()` 运行期校验容量、天花板、表有序/无重复、规则首字节分组完整。
- 实测 `NickFilter_RuleMemoryBytes() = 2836` 字节（日志 `nick-filter-unit.log` 首段），测试断言 `0 < mem <= 8192` 且 `ValidateRules()==0`。
- 单次判定栈上仅 `nick_result_t`（约 190 字节）与少量局部变量，全程无 `malloc`。

### 7. 单次判定开销

基准 `tests/nick_filter_bench.c` 把新组件与基线提交中逐行复制的 `ClientCleanName`（`tests/client_clean_name_baseline.c`）在同一机器、同一语料、交替轮次下对比；`--check` 以 200 ns 单次硬预算为门禁。最近一次一键脚本（`-O2`，日志 `nick-filter-bench.log`）：

- 组件中位数 **23 ns/次**，`--check` 绝对预算门禁 **PASSED**（限 200 ns）。
- 常见 ASCII 名字逐类比值约 1.37–2.0×（如 18 字符 `QuakeFanatic_2026`：基线 11.01 ns / 组件 15.21 ns，1.38×；最短 `Fox`：2.68 / 5.28 ns，1.98×）；含 Unicode/表格查找的对抗类约 2.9–6.2×，绝对耗时 8–56 ns。
- 说明：基线 `ClientCleanName` 是不含任何策略的叶子字节拷贝，而新组件额外承担严格 UTF-8 解码、多表规范化、字符分类与规则匹配；两者绝对开销都在几十纳秒量级，相对登录链路的 userinfo 解析与网络 I/O（微秒/毫秒级）可忽略。热路径为单遍 O(n) 常量查表、无分配无锁，并为纯 ASCII 登录主流提供了无 strlen 二次扫描的紧凑快路径。

### 8. 一千次并发判定无数据竞争、结果一致

`TestConcurrency1000` 创建 **1000 个线程**，经 `pthread_barrier` 同时释放，每线程对 49 个语料（覆盖全部四类输入与对抗样本）执行 32 轮共 1,568,000 次判定；每个结果与单线程预计算的期望逐字段比较（verdict/flags/codepoints/skeleton/matched_rule）。结果：`concurrent judgments completed, mismatches=0`，总检查数 252,437 全部通过。

- ThreadSanitizer（`-fsanitize=thread -g -O1`，`halt_on_error=1`）下整套件通过，`nick-filter-tsan.log` 无 `WARNING: ThreadSanitizer` / data race 报告。
- 根本原因：组件无可变全局状态，所有规则表只读，判定状态全部在线程栈/调用方结果中，因此无需锁即可保证可重入与一致性。

### 9. 登录流程可直接调用与工程集成

- 唯一昵称汇聚点 `ClientUserinfoChanged()`（`ClientConnect` 首次连接与每次 userinfo 更新都会调用）已接入 `ClientSanitizeName()`；拒绝路径可观测（日志 + 客户端 `print` + 占位名），接受路径仍走原 `ClientCleanName`，保留 `^颜色` 码、连续空格与 `MAX_NETNAME` 截断行为。
- 原生模块：`cmake --build build-nick --target qagame_baseq3` 成功产出 `build-nick/Release/baseq3/qagame.so`，`nick_filter.c` 与改动后的 `g_client.c` 在项目 `-Wall -Wimplicit -Wshadow -Wstrict-prototypes -Wformat=2 ...` 下零告警（日志 `nick-filter-game-build.log`）。
- QVM 模块：`cmake --build build-qvm --target qagameqvm_baseq3` 用 q3lcc 成功编译 `nick_filter.asm`/`g_client.asm` 并链接 `Release/baseq3/vm/qagame.qvm`（日志 `nick-filter-qvm-build.log`）；头文件按 `Q3_VM` 选择引擎 `q_shared.h`/`bg_lib.h` 环境，并用本地字节比较替代 QVM 子集缺失的 `memcmp`。
- CTest：`ctest --test-dir build-nick-check` → `1/1 Test #1: nick_filter_test ... Passed 0.09 sec`，`100% tests passed`（`nick-filter-ctest.log`）。
- 备注：本机未安装 SDL2 开发包，默认含客户端的 CMake 配置会在 `cmake/libraries/sdl.cmake` 报缺 SDL2（环境既有问题，与本次改动无关）；验收脚本统一使用 `-DBUILD_CLIENT=OFF`，服务端游戏模块、测试与 QVM 均不受影响。

## 复现实验

```bash
cd /home/dev/feedback/uid76664
bash tests/run_nick_filter_checks.sh
# 期望末尾：All NickFilter mandatory checks passed. Logs: artifacts/verification

# 单独运行套件
cc -std=c11 -Wall -Wextra -Werror -pthread \
  tests/nick_filter_test.c code/qcommon/nick_filter.c \
  tests/client_clean_name_baseline.c -o /tmp/nf_test && /tmp/nf_test

# 基准门禁
cc -std=c11 -O2 -pthread tests/nick_filter_bench.c \
  code/qcommon/nick_filter.c tests/client_clean_name_baseline.c -o /tmp/nf_bench
/tmp/nf_bench --check

# CMake/CTest
cmake -S . -B build -G Ninja -DBUILD_TESTS=ON -DBUILD_CLIENT=OFF \
  -DBUILD_GAME_QVMS=OFF
cmake --build build --target nick_filter_test -j$(nproc)
ctest --test-dir build --output-on-failure
```

## 日志清单（`artifacts/verification/`）

- `nick-filter-unit.log`：严格告警构建下 252,437 项检查全过。
- `nick-filter-asan.log`：ASan+UBSan 全过，无越界/泄漏/未定义行为。
- `nick-filter-tsan.log`：TSan 全过，1000 线程零竞争、零不一致。
- `nick-filter-bench.log`：基准逐类比值与 `--check` 预算结果。
- `nick-filter-ctest.log`：CTest 通过记录。
- `nick-filter-cmake-config.log` / `nick-filter-cmake-build.log`：CMake 配置与测试目标构建。
- `nick-filter-game-build.log`：原生 `qagame.so` 集成构建。
- `nick-filter-qvm-build.log`：q3lcc `qagame.qvm` 集成构建。
