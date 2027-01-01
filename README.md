# Aothersampler

**Aothersampler** 是一个基于 [libllsm2](https://github.com/Dreamtonics/libllsm2) 的 UTAU 兼容重采样器（resampler）。
它不依赖 WORLD、不依赖神经网络声码器，直接用 LLSM2 的 Layer 0 / Layer 1 参数化完成
“分析 → 改音高/频谱 → 重新合成”，重点优化中音区与高音区的音色稳定性和干净程度。

- 语言：C99
- 输出：44.1 kHz / 16-bit PCM / 单声道 WAV（非 44.1 kHz 输入会先重采样到 44.1 kHz）
- 协议：UTAU resampler 命令行协议（OpenUtau / UTAU 均可调用）
- 许可证：GPL-3.0-or-later（见 [LICENSE](LICENSE) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）

## 特点

- **纯 LLSM2 后端**：pyin F0 → `llsm_analyze`（Layer 0）→ `llsm_chunk_tolayer1`（NFFT 2048）→
  RPS 相位同步 → 帧时间映射 → 逐帧修改 F0 / `VTMAGN` / `VSPHSE` → 相位传播 → `llsm_synthesize`。
- **变调与共振峰（与 Moresampler / WORLD 对齐，共振峰固定）**：
  - **默认 α = 0（共振峰固定）**：`VTMAGN` 不随音高移动，音高怎么变声道大小/元音身份都不变，和 Moresampler 一致。
    单音高实测对比 moresampler：G3–C5 逐次谐波包络相关 0.994–0.998、标准差 0.8–1.7 dB；E5–C6 在 12 kHz 以内 0.8–1.3 dB。
    （之前默认 α = 1 的全跟踪等于经典波形重采样 dop：升 5 个半音所有共振峰升高 1.335×，大跨度时像变声器/花栗鼠，
    已改为可选：`AOTHERSSAMPLE_FT=1` 可切回经典行为，0..2 任意取值用于标定。）
  - **`g` 是叠加在 α 之上的手动共振峰偏移**（经典 UTAU 语义：`+g` 下移更沉、`-g` 上移更亮，`factor = 10^(-g/200)`）。
    总缩放 `= (new_f0/old_f0)^α × 10^(-g/200)`；默认 α=0 时共振峰只由 `g` 控制。
  - **唇辐射（lip filter）补偿**：LLSM layer-1 合成时按目标 f0 乘回 `|lip(k·f_new)|`，分析时按源 f0 除掉 `|lip(k·f_old)|`；
    低中频 `|lip| ∝ f` 而 6 kHz 以上趋于平坦，不补偿时升调会让 6 kHz 以上相对低中频少 `r` 倍（高音发闷、像被 `g` 往下拉）。
    现在在包络上预乘 `|lip(f/r)| / |lip(f)|`，谐波幅度和高音音色与 moresampler 对齐。
  - **LF 声门源倾斜修正（仅升调）**：LLSM layer-0 合成会按“第 k 次谐波”重新乘 LF 源倾斜 `S(k)=LF(k)/(k·LF(1))`，
    而共振峰固定的变调需要按绝对频率保留录音的谱包络，所以升调时在 `VTMAGN` 上补偿
    `S(f/old_f0) − S(f/new_f0)`（按帧 `Rd` 查表）。不补偿时高音第 2–12 次谐波会比 moresampler 亮 6–10 dB（发尖发薄）；
    降调方向实测 moresampler 本身也保持逐次谐波倾斜，故降调不修正。
  - **噪声 PSD 同步搬移**：气噪 PSD 的频率轴按同一 `formant_scale` 重采样（按 `nfreq` 二分插值），
    变调/共振峰偏移时气声共振峰跟着谐波走，不会停留在源位置。
  - 目标音高高于源音高时，按新基频把超过 Nyquist 的谐波从 `VSPHSE` 中裁掉，避免高音混叠；
  - 目标音高低于源音高时，用 LF 声门模型相位补足新增谐波的 `VSPHSE`，避免降调后高频发闷；
  - 每帧按新 f0 重新由 VTMAGN 采样谐波幅度（含 LF 声门源频谱与 lip filter）。
- **密集音高下的音色稳定**：pitch 点过密（例如每 4 ms 就在两个音之间来回跳的“栅栏”曲线）时，
  LLSM2 的 5 ms 帧网格无法逐帧跟随，谐波栈会每帧换一套、相位与谱包络一起翻，最终塌成宽带噪声。
  Aothersampler 在取目标 F0 时先对连续 pitch 曲线做抗混叠（子网格间距取 `min(帧间隔, pitch 点间隔)/4`，
  按当前 tempo 自适应：108 BPM 下 4× 帧长的 1.25 ms，200 BPM 下 pitch 点缩到 3.125 ms 时同步缩到 0.78 ms，
  避免子网格与 pitch 点间隔成简单比产生混叠；再叠 σ=3.5 ms 高斯加权，250 Hz 抖动衰减约 130 dB），
  然后`modify_spectrum`、
  `fit_harmonics` 与相位传播共用这一条平滑轨迹，所以无论 pitch 多密，输出的谱包络/气噪/谐波数与平直
  音高时一致。5–10 Hz 的正常颤音保持约 100%，12 Hz 约 80%，正常的 50 ms 八度滑音仍能走到位。
- **响度一致**：每次渲染会统计实际被映射进本音符的源帧（`src_lo..src_hi`）与输出浊音帧的 RMS，
  把谐波通道对齐到源区间 RMS（限幅 0.1–16 倍，覆盖低音区约 24 dB 的合成电平差），噪声通道单独限制在 ≤1.6 倍，避免低音补响度时把气噪一起放大成“沙”。
- **渲染速度**：同一进程只分析本音符实际用到的采样区间（含 120 ms 余量），比整段分析长采样快约 3–5 倍；`libllsm2` 的谐波分析与 layer1 逐帧转换加了 OpenMP 并行（Windows 版也已静态链入 libgomp）。单音符约 0.05–0.09 s，本机 5 并发渲染《花弁》1459 个音符全程约 30 s。
- **UTAU 参数**：offset / length / consonant / cutoff / velocity / volume / modulation /
  tempo / Base64 RLE pitchbend 均已实现；除经典 flags 外，新增 `Ab` 气声、`At` 张力、`Ao` 开合度三个 -100..100 的数值参数（只接受原生 `Ab`/`At`/`Ao`，不识别其他引擎的 flag 名）。
- **自包含 WAV I/O**：不依赖 libsndfile，支持 8/16/24/32-bit PCM、32/64-bit float、
  `WAVE_FORMAT_EXTENSIBLE`，多声道自动下混为单声道。

## 构建

需要：`gcc`（支持 OpenMP）、`make`、`git`、`pthread`。

```bash
# 1. 拉取并编译 libllsm2 + ciglet + libgvps + libpyin 到 ./external 与 ./deps
./scripts/bootstrap_deps.sh

# 2. 编译 Aothersampler，生成 ./resampler
make
```

依赖只从上游 GitHub 仓库拉取，不随仓库分发。之后如需清理构建产物：

```bash
make clean
```

### Windows（32 位 UTAU 重采样器）

需要 `mingw-w64`（`i686-w64-mingw32-gcc` / `ar` / `strip`）。在 Linux 或 WSL 中运行：

```bash
./scripts/build_win32.sh
# 或 make win32
```

脚本会把四个依赖静态交叉编译到 `deps-win32/` 并生成根目录的 `resampler.exe`：
PE32 32 位控制台程序，静态链接，仅导入 `KERNEL32.dll` 与 `msvcrt.dll`，可直接被
UTAU / OpenUtau 调用。Windows 入口使用 `wmain` 并把路径转为宽字符 `_wfopen`，
因此日文/中文声库与工程路径不会因系统 ANSI 代码页丢失。交叉编译固定使用
`-msse2 -mfpmath=sse`，避免 32 位 x87 扩展精度在 libllsm2 的噪声滤波器里造成发散。

## 用法

```text
resampler <in.wav> <out.wav> <pitch> <velocity> [flags] [offset] [length]
          [consonant] [cutoff] [volume] [modulation] [tempo] [pitch_string]
```

示例：

```bash
./resampler in.wav out.wav C4 100 "" 0 1000 0 0 100 0 "!120" "AA"
```

| 参数 | 说明 |
| --- | --- |
| `in.wav` / `out.wav` | 输入 / 输出 WAV。输出为 `nul` 或 `/dev/null` 时直接退出（兼容 UTAU 的静音渲染）。 |
| `pitch` | 音名（如 `C4`、`A#3`、`Bb3`）或频率（Hz）。八度换算为 `(octave + 1) * 12 + 音级`，A4 = 440 Hz。 |
| `velocity` | 0–200，辅音区时长/速度倍率 `2^(1 - velocity/100)`。100 = 原始长度，200 = 0.5×，0 = 2×。 |
| `flags` | 见下方 Flag 表；未知 flag 会被忽略。 |
| `offset` | 源音频起始位置（ms）。 |
| `length` | 输出目标总时长（ms）。拉伸区目标时长 = `length − velocity 倍率 × consonant`；输出文件正好 `length` ms。 |
| `consonant` | 不参与拉伸的辅音/起音区长度（ms），会随 `velocity` 伸缩。 |
| `cutoff` | 源音频结束位置。负值 = `offset - cutoff`（相对起点）；非负值 = 文件末尾前 cutoff ms。 |
| `volume` | 百分比，100 = 不变，线性缩放。 |
| `modulation` | 保留源音高起伏的百分比（0–100，超出不强制截断）。按比例（音分）伸缩：`new_f0 × (src_f0 / base_f0)^(mod/100)`，以源 F0 中位数为基准；这样升到高音区后颤音深度不会相对变浅。 |
| `tempo` | 形如 `!120`；用于把 pitchbend 的 tick 换算为秒：`tick = 60 / (tempo × 96)`。 |
| `pitch_string` | UTAU Base64 / RLE 音高曲线，6-bit Base64 每 2 字符组成有符号 12-bit 值；`#N` 表示重复前一个值 N 次；默认 `AA`。 |

时间映射规则与常见 UTAU resampler 一致：

- 起音区 `[offset, offset + consonant]` 映射到 `velocity × consonant` 的时长；
- 输出总时长 = `length`（与 MORESampler 一致）；拉伸区目标时长 = `length − velocity × consonant`；
- 若源拉伸区比目标拉伸区长，直接截取源拉伸区前目标时长（不做时间压缩）；
- 若源拉伸区比目标拉伸区短，把整个源拉伸区均匀时间拉伸到目标时长；
- 帧间隔为 220 samples @ 44.1 kHz ≈ 4.99 ms，帧间做声道/噪声参数的线性与圆周相位插值；
- 输出首尾加 2 ms / 5 ms 半余弦淡入淡出，`volume` 导致峰值超过满刻度时对整音符统一降增益而不硬削波。

### Flag 表

| Flag | 范围 / 默认 | 状态 | 行为 |
| --- | --- | --- | --- |
| `g<N>`（别名 `genc<N>`） | -100..100，默认 0 | 已实现 | 共振峰平移，叠加在自动全跟踪之上：`+g` 下移（更沉）、`-g` 上移（更亮），`factor = 10^(-g/200)`，总缩放 `= (new_f0/old_f0)^α × 10^(-g/200)`。`g=0` 已与 dop 等经典引擎一致；旧工程中用于补偿旧 0.40 跟踪的 `g` 应移除。大小写不敏感，`genc-25` 与 `g-25` 等价。 |
| `t<N>` | 音分（cents） | 已实现 | 在音符音高上叠加固定音分偏移。 |
| `b<N>` | 0..100，默认 0 | 已实现 | 辅音增强。以 ±5 帧窗口估计清音比例，对清音/辅音帧增益 `1 + (b/20) × 清音比例`。 |
| `B<N>` | 0..100，默认 50 | 已实现 | UTAU 气声增益。噪声分量相对 50 做 ±6 dB 调整（0 → -6 dB，100 → +6 dB）。|
| `Ab<N>` | -100..100，默认 0 | 已实现 | 独立的气声强度，按气声语义实现：`Ab>0` 时谐波幅度 ×`(1 − Ab/100)`、噪声幅度 ×`(1 + Ab/100)`，并对 3 kHz 以下噪声做渐进衰减（越靠低频衰减越多）；`Ab<0` 时只衰减噪声，幅度 ×`((Ab+100)×0.008 + 0.2)`（-100 → ×0.2），谐波不变。与 `B`/`b` 互不影响；增益在 RMS 匹配之后施加，不做响度补偿。 |
| `At<N>` | -100..100，默认 0 | 已实现 | 声门张力（对应 TENC 张力）。调节 LF 声门参数 `Rd`：`+At` 让声门闭合更陡、声音更亮更紧，`-At` 更柔更松；`Rd` 按 `0.35^(At/100)` 缩放并限幅 0.05..3.0，用 LF 相位差同步 `VSPHSE`。同时把 old/new `Rd` 的 LF 频谱幅度比（以基频归一化）按频率插值施加到噪声 `NM→psd[]`，并对 `NM→psd[]` 做 `-18..+6.9 dB` 限幅（正侧与 MORESampler 的 ±0.8 neper 限幅一致），使气噪随声门明暗同步变化。 |
| `Ao<N>` | -100..100，默认 0 | 已实现 | 开合度，按二阶谐振器响应实现：以 `f0` 为锚点（0 dB），其余频率按 `-ln|H|·Mo/300` 倾斜（`Mo=+100` 时 Nyquist 附近约 +26 dB）；同一 dB 曲线同时施加到谐波包络 `VTMAGN` 与噪声 `NM→psd[]`，使整个频谱（含气噪）一起明暗变化。`+Ao` 更开更亮，`-Ao` 更闷更收。 |
| `O<N>` | -100..100，默认 0 | 已实现 | 固定频率亮度 shelf。500 Hz 以下 -10×O/100 dB，2 kHz 以上 +10×O/100 dB，中间余弦过渡（与 tn_fnds 同形）。与 `Ao` 的区别是 `O` 使用固定频率锚点，`Ao` 以 f0 为锚点。 |
| `W<N>` | 数值 | 已实现 | `N ≥ 50`：把所有浊音帧 F0 强制为 N Hz；`N < 0`：强制清音。0..49 保留原逻辑（忽略）。 |
| `p<N>` | dB，缺省数字时为 6.0 | 已实现 | 峰值归一到 `-N` dBFS。在响度匹配之后、`volume` 之前执行。 |
| `d<N>` | 0..20，默认 5 | 部分实现 | 源 F0 平滑半径（帧）。只作用于 `modulation` 保留的源音高起伏；分析仍使用原始 pyin F0，避免模糊谐波提取。 |
| `e` | 开关 | 兼容 no-op | 直拉模式。Aothersampler 本身不做循环，拉伸区始终按帧插值直拉，等价于 `e` 常开。 |
| `A<N>` | 0..100，默认 0 | 保留 | 已解析但不生效（tn_fnds 的音高过渡自动音量）。 |

### 其他环境变量

- `AOTHERSSAMPLE_FT=0..2`：共振峰跟踪指数 α（默认 0.0 = 共振峰固定，与 Moresampler 一致；1 = 经典 dop 式全跟踪）。
  仅用于对比/标定，正常使用留空即可。
- `AOTHERSSAMPLE_LN=<dB>`：逐音符响度归一的目标 RMS 电平，**默认开启，目标 -18 dBFS**——每个音符输出
  整体缩放到同一响度（音符内部动态保留），抹平声库录制不均导致的音符间音量差；宿主的逐音符 vol
  自动化在归一之后叠加，不受影响。设 `AOTHERSSAMPLE_LN=off` 可关闭（完全保持源素材电平）。
- `AOTHERSSAMPLE_G=<dB>`：全局共振峰偏置（相当于给所有音符追加 g flag），正 = 更暗/更成人向，
  负 = 更亮/更年轻。用于不改工程全局调整音色年龄感。
- `AOTHERSSAMPLE_VERBOSE=1`：向 stderr 打印解析后的参数、flags 与输出长度。
- `LLSM_PBP=1`：浊音帧改用 LLSM2 的 PbP（Pulse-by-Pulse，LF 声门脉冲重叠相加）合成路径，
  默认使用 Layer 1 谐波叠加合成。

## 渲染流程

```text
WAV 输入（必要时重采样到 44.1 kHz）
  │
  ├─ pyin F0 估计（50–1100 Hz，hop 220 samples）
  │
  ├─ llsm_analyze：Layer 0（HM 谐波幅度/相位 + NM 噪声 PSD）
  ├─ llsm_chunk_tolayer1(2048)：VTMAGN 谱包络 + Rd 声门参数 + VSPHSE 源相位
  ├─ llsm_chunk_phasesync_rps：RPS 相位同步
  ├─ 移除 Layer 0 的旧 HM，强制合成时从修改后的 Layer 1 参数重建谐波
  │
  ├─ UTAU 时间映射（offset / consonant / length / cutoff / velocity）
  ├─ 帧插值（demo-stretch 风格：HM/NM、VTMAGN、VSPHSE 圆周插值）
  ├─ 逐帧写入目标 F0（音符 + pitchbend + t + modulation + W）
  ├─ pitch 轨迹抗混叠与平滑：连续 pitch 曲线按 tempo 自适应子网格（min(帧, pitch 点)/4）高斯平均（σ=3.5 ms）→
  │  log2 音分域两遍 3 点均值（零相位）→ 150 音分/帧斜率限制；仅作用于浊音段
  ├─ 用同一条平滑 F0 做 modify_spectrum / fit_harmonics，避免音色逐帧翻转
  ├─ modify_spectrum：全共振峰跟踪（r^α）+ g 偏移；唇辐射补偿；O；Ao（VTMAGN 与噪声 psd 同曲线倾斜）；Ab 低频噪声整形；噪声 psd 按同一 formant_scale 搬移
  ├─ apply_tension：At（调整 Rd、LF 相位，并把 LF 幅度比同步到噪声 psd）
  ├─ fit_harmonics：按新 f0 裁掉 > Nyquist 的谐波，或用 LF 相位补足低音谐波
  │
  ├─ llsm_chunk_phasepropagate：按目标 F0 积分传播相位
  ├─ llsm_synthesize(use_l1=1)：谐波叠加 + 噪声合成（可选 PbP）
  ├─ 整句浊音 RMS 匹配（只统计实际映射到的源帧区间）；b 帧增益、B/Ab 噪声增益、Ab 正档谐波衰减（RMS 匹配之后）
  ├─ 裁剪到 UTAU 目标总时长 length；首尾 2 ms / 5 ms 半余弦淡入淡出
  └─ p 峰值归一化 → volume → 峰值保护（> 1.0 时整音符降增益） → 16-bit PCM 输出
```

## 目录结构

```text
Aothersampler/
├── Makefile
├── scripts/bootstrap_deps.sh   # 拉取并编译第三方依赖
├── src/
│   ├── main.c                  # UTAU 命令行协议解析
│   ├── utau.c / utau.h         # 音名、flags、Base64 RLE pitchbend
│   ├── wavio.c / wavio.h       # 自包含 WAV 读写
│   └── llsm_render.c / .h      # LLSM2 分析、变调、频谱修改与合成
├── LICENSE                     # GPL-3.0
└── THIRD_PARTY_NOTICES.md
```

## 已知限制

- 输出固定为 44.1 kHz、单声道、16-bit PCM；输入支持其他采样率/多声道，但会先转换。
- 高音区谐波数量天然减少；Aothersampler 通过全共振峰跟踪（`new_f0/old_f0`，与经典重采样一致）加唇辐射补偿保留高音音色和亮度，但不会凭空补出源采样里不存在的谐波。
- 帧间隔固定约 5 ms，极短的辅音瞬态分辨率受此限制。
- `e` 为兼容 no-op；`A` 仅解析不生效；`W` 只支持固定频率覆盖/强制清音，不含 tn_fnds 的 fry 随机化。
- `Ab>0` 会同时压低谐波与抬高噪声；若声库采样本身几乎无气声，正值的耳语化效果会较有限。
- 依赖 libllsm2（GPL-3.0）；再分发二进制时请遵守 GPL-3.0 的源码提供义务。

## 许可证

Aothersampler 以 **GPL-3.0-or-later** 发布，完整条款见 [LICENSE](LICENSE)。
第三方组件及其许可证见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## Android / ARM64 .so 构建

OpenUtau 手机版（bionic/Android）dlopen 的 .so 必须用 Android NDK 编译——桌面 glibc
交叉编译版 NEEDED 依赖 `libc.so.6`/`libm.so.6` 且带 GLIBC 版本符号，在 Android 上
dlopen 必失败（"已导入但无法加载"）。

```bash
# 需要 Android NDK (r27c 测试通过)，API level 21+ 均可
PATH=/path/to/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH \
CC=aarch64-linux-android21-clang AR=llvm-ar STRIP=llvm-strip \
  bash scripts/build_so_aarch64.sh
# KEEP_SYMBOLS=1 保留符号表（便于对比，体积 +15KB）
```

产物对齐 Android NDK 语义：NEEDED 为 `libm.so`/`libdl.so`/`libc.so`（bionic），
无 GLIBC 版本符号，SONAME 为 `Aothersample.so`，导出
`aothe_main`/`aothe_render`/`resample`/`utau_resample`（均为 argv 式 CLI 兼容入口）。
单线程（无 OpenMP，仅 pragma，libgomp 无法以 PIC 静态链入）。
