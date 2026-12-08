# 近战连招帧率无关时序

## 问题

Gauntlet 的一次攻击在 `code/game/bg_pmove.c` 的 `PM_Weapon()` 中固定占用
400 ms 的 `weaponTime`，连招判定对应攻击动作约 70% 的位置，即
`400 * 70 / 100 = 280 ms`。旧链路只把当前命令里的攻击位交给 `PM_Weapon()`；
如果按下第二个动作时上一段攻击的 `weaponTime` 还未结束，这次点按不会进入
跨动作缓冲。客户端帧率和命令采样粒度会改变按键被归入哪一条命令，因此
30/60/144 fps 下的接通表现不一致。

## 实现

`code/game/g_combo.h` 和 `code/game/g_combo.c` 是不依赖引擎类型的纯 C99
时序核心。所有时间都使用调用方提供的绝对毫秒时间戳，不按帧累加时间，
避免长时间运行时整数截断或累计误差让窗口漂移。

核心状态保存一次攻击的开始时间、70% 连接点、攻击结束时间和输入缓冲到期
时间。在 `ClientThink_real()` 处理每条客户端命令时，
`code/game/g_active.c` 中的 `Combo_TrackClientCommand()` 先区分物理攻击
边沿和合成重放位，再把 Gauntlet 挥砍期间的新按键交给核心。按键早于 280 ms
到达时会保留到绝对连接点；达到连接点后，核心在缓冲有效期内持续把攻击意图
反映到当前 `usercmd_t`，直到 `PM_Weapon()` 开始下一次挥砍并由
`Combo_ObservePmove()` 建立新的 400 ms 时间线。

这套处理不修改网络协议和 `usercmd_t` 布局，也不改变 `CheckGauntletAttack()`
必须命中才真正启动 Gauntlet 动作的既有规则。

## 验证

直接运行独立测试：

```sh
./tests/run_combo_timing_tests.sh
```

或使用 CMake：

```sh
cmake -S . -B /tmp/ioq3-combo-tests \
    -DBUILD_CLIENT=OFF -DBUILD_RENDERER_GL1=OFF -DBUILD_RENDERER_GL2=OFF \
    -DBUILD_GAME_QVMS=OFF -DBUILD_COMBO_TIMING_TESTS=ON
cmake --build /tmp/ioq3-combo-tests --target combo_timing_test
ctest --test-dir /tmp/ioq3-combo-tests --output-on-failure
```

测试覆盖：

- 30/60/144 fps 的帧量化时间戳下，280 ms 的 70% 连接点都能形成下一段连招。
- 连接点前后 1 ms、缓冲边界和过期按键。
- 每组 20000 个确定性按键抖动样本，三个帧率的接通数差异不超过 2%。
- 连续 3600 次攻击模拟一小时对战，每次窗口偏移都固定为 280 ms。
- 每秒百万次命令级输入处理的最佳耗时和相对基线比例。

游戏模块可在缺少 SDL2 开发包的环境中用仅服务器/游戏模块配置编译：

```sh
cmake -S . -B /tmp/ioq3-game-build \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_CLIENT=OFF -DBUILD_RENDERER_GL1=OFF -DBUILD_RENDERER_GL2=OFF \
    -DBUILD_GAME_QVMS=OFF
cmake --build /tmp/ioq3-game-build --parallel 4 --target qagame_baseq3
```
