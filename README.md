# Ricoh CX3 自制固件（固件 1.11 补丁）

给理光 CX3（固件 1.11）用的自制固件。本仓库**只包含我们自己写的代码**：构建脚本、补丁、在相机上运行的人脸检测模块（M32R 汇编和 C）以及测试。**不含**理光原厂固件、反编译代码或任何原厂数据。构建时需要你自己的原厂固件文件，构建脚本会逐字节核对原厂内容，不对就停止。

## 先读这一段：v18 把相机刷成了砖，不要相信 AI

**本项目的代码、逆向分析和「验证」绝大部分是 AI 做的，用的是 Anthropic 的 Claude（Claude Code）。把相机刷成砖的 v18 是 Claude Opus 5.5 做的。** 2026-12-18，Claude Opus 5.5 构建了第 18 版（v18），报告「检查全部通过」，随后它被刷进了我们自己的 CX3，相机从此开不了机，到现在还没有修好。

- Claude Opus 5.5 判定固件里一块 5.7 KB 的区域「没人用」，依据只是「全固件找不到指向它的地址」。那里其实是相机第二个处理器的程序。
- Claude Opus 5.5 做的每一项检查都只验证了它自己写的那部分，没有一项验证整台相机还能不能开机。
- 出事以后接手的是 Claude Fable 5.2。它对原因的第一次分析也是错的，白白多试了一轮；之后的整机模拟、这份说明和救砖方案是它做的，同样没有在真机上验证过。

（哪个模型做了哪一步，是从当时的会话记录里核对的。）

所以：

- **不要因为 AI 说「已验证」「安全」「这里是空的」就相信，包括本仓库里的每一句说明。** 这些话当时也都说过。
- 本仓库其他功能占用的固件空位，是用同一种方法判定的（见下面「占用的固件空间」）。它们没有出事，只说明到目前为止没有出事。
- 刷写自制固件可能让相机永久无法使用，而且我们**没有找到任何靠按键恢复的办法**。本项目不提供任何担保，只适用于 CX3 固件 1.11。只有在你接受相机可能再也修不好时才使用。
- v18 对应的构建选项（`more`：35 种胶片 + 中文用途提示）已被禁用，执行会直接报错。v18 的固件文件没有发布。

完整经过和教训：[docs/v18-brick-lessons.md](docs/v18-brick-lessons.md)。

## 功能

| 构建选项 | 功能 |
|---|---|
| （总是） | 5 种图像模式换成胶片风格：Velvia 50、Provia 100F、Astia 100F、Tri-X 400、Ektar 100（由 RawTherapee Film Simulation HaldCLUT 拟合成相机自己的色调曲线和色彩矩阵）；B&W(TE) 改为彩色 + 柔和锐度 |
| `lv` | 实时取景 56 fps（原厂 29.4 fps） |
| `menu` | 「图像设置」菜单增加到 7 行 |
| `lang` | 日本地区机身也能选全部语言（包括中文） |
| `raw` | 画质 N 时同时记录 RAW (DNG) + JPEG |
| `packs` | 可滚动的胶片列表，共 23 行：7 个基本模式 + 16 种胶片（Portra 160/400/800、Superia、Velvia、Acros、HP5、Pola 672、Fuji 400H、人像等），每种自带色调曲线和 24 色相增益（需要 `menu` 和 `lang`） |
| `fdload` | 人脸检测扩展：从 SD 卡加载人脸检测模块（见下） |
| `faceev` | 半按快门对脸部点测光时曝光 +0.5 EV |
| `rec80` | 拍照后的「记录中」提示框换成 80 年代风格的黑底白框画面。**在真机上没有生效**（仍显示原厂提示框），原因未查明 |
| `grain` | 给拍好的照片加胶片颗粒和暗角，强度按所选胶片而定（需要 `packs`）。RAW+JPEG 时跳过 |
| `more` | **已禁用。** 这就是把相机刷成砖的 v18 |

### 各功能在真机上的情况

只在一台 CX3 上试过。「运行过」指带这个功能的固件刷进相机后能正常开机和拍照，不代表每种模式都测过。

| 功能 | 真机情况 |
|---|---|
| 胶片风格、`lv`、`menu`、`lang`、`raw`、`packs`、`fdload` | 运行过（到 v17 为止的各个版本） |
| `faceev` | 运行过，效果没有单独确认 |
| `grain` | 运行过，照片上能看到颗粒和暗角；有一张照片没有效果，原因未查明。每张 1000 万像素照片估计多花约 2 秒，未实测 |
| `rec80` | 运行过，但画面没有出现 |
| `more`（v18） | 相机变砖 |

### 混合人脸检测（`fdload` + SD 卡上的模块）

脸部优先对焦时，原厂硬件检测器继续负责实时跟踪；SD 卡上的模块在后台用 **YuNet**（手写 M32R 汇编、int8、在灰度相机画面上微调过的权重）每约 0.4 秒检测一次。硬件漏掉的脸会加入对焦列表，因此也参与原厂的对焦、人脸测光和人脸框显示。

- 竖拍（±90°）：根据相机的方向传感器把画面转正再检测。旋转方向会自动校准，确认后写入卡上的 `FACEROT1.BIN` / `FACEROT2.BIN`；未确认的方向不会加脸。
- 超过 0.6 秒的检测结果直接丢弃；脸框对应的画面超过 0.8 秒就不再使用。
- 加载器的防崩溃：首次使用前写 `FACEDET.TRY`，3 次检测成功后写 `FACEDET.OK`。有 TRY 没有 OK（上次失败）时自动用原厂检测。
- 模块自己的防崩溃（第 5 版）：每次启动写一个 `YUM5T<n>.TRY`，3 次检测成功后写 `YUM5.OK`；连续 5 次启动都没有 OK，模块就保持关闭。
- 开关（卡根目录放文件）：`FACEDET.OFF` = 原厂检测；`FACEDET.SW` = 纯软件模式（只用 YuNet）。
- 日志：`FDLOAD0.TXT`（加载）、`HYB<s><f>.TXT`（检测记录）、`DMP<s><d>.RAW`（硬件和 YuNet 结果不一致时的检测输入图）。`<s>` 是会话编号（0–9 循环，计数在 `YULOG.BIN`），用到某个编号时先删掉它的旧文件，所以卡上最多留最近 10 次的记录。删除功能也有保护：第一次删除前写 `YUDEL5.TRY`，成功后写 `YUDEL5.OK`；有 TRY 没有 OK 时不再删除。

模块版本的真机情况：第 4 版在相机上运行过。这里发布的是第 5 版（检测阈值 0.80、上面的日志循环和两个保护），它在模拟器里通过了 8 个场景共 96 项检查，也已经放到过相机的卡上，但相机上的运行记录还没有读回来核对。

## 需要准备

1. **原厂固件 1.11**（理光官网下载的更新包，解压后的 `MLAUNCH3` 和 `MLAUNCH8`）。用环境变量 `CX3_FW_DIR` 指向这个文件夹，或者放到仓库里的 `stock/` 文件夹。
2. **RawTherapee Film Simulation Collection** 的 `HaldCLUT.zip`（CC BY-SA 4.0，RawTherapee 网站下载）。
3. Python 3 + numpy + Pillow。
4. 人脸模块需要 **m32r-elf 交叉工具链**（binutils + gcc，以及测试用的模拟器 `m32r-elf-run`），默认路径 `~/m32r/tc/bin/m32r-elf-*`（Linux 或 WSL）。

## 构建

```bash
# 1. 在相机上运行的模块（Linux / WSL）
bash face/yunet_asm/build_m32r.sh        # YuNet 汇编库
bash face/fdload/build.sh                # 固件内的加载器（fdload）
bash face/faceev/build.sh                # 脸部曝光补偿（faceev）
bash recmsg/fw/build.sh                  # 「记录中」画面（rec80）
bash face/yumod/boot/build.sh            # -> FACEDET_BOOT.BIN（卡上改名为 FACEDET.BIN）
bash face/yumod/hyb/build.sh             # -> YUMOD_HYB.BIN（卡上改名为 YUMOD.BIN）

# 2. 固件（不带 grain）
export CX3_FW_DIR="/path/to/CX3 Update/Firmware rel 1.11"
python build_film.py HaldCLUT.zip out0 lv menu lang raw packs fdload faceev rec80

# 3. 颗粒和暗角：先按上一步的胶片列表生成配置，再构建模块，最后构建带 grain 的固件
python grain/gen_hook.py out0
bash grain/build.sh
python build_film.py HaldCLUT.zip out lv menu lang raw packs fdload faceev rec80 grain

# 4. 检查：每个改动的字节都必须在允许的位置，校验和正确
python verify_film.py out lv menu lang raw packs fdload faceev rec80 grain
```

输出在 `out/CX3 Update/Firmware rel 1.11/`。构建时会核对每一处原厂字节；原厂文件不对就停止。用上面这组选项构建出来的固件（校验和 `9061cc73`）和我们在相机上运行过的 v17 逐字节相同。选项可以少选，但少选后的组合我们没有在相机上试过。

**`verify_film.py` 通过只说明「改动都落在脚本自己声明的位置上」，不说明这些位置是安全的。** v18 也通过了同类检查。刷机前请再做下面这一步。

## 刷机前：整机开机对比

```bash
cd sim && sh build.sh
bash run.sh "$CX3_FW_DIR/MLAUNCH3" 900 -q -lazy -logpts lp4.txt -inputs in_power.txt > stock.txt
bash run.sh "../out/CX3 Update/Firmware rel 1.11/MLAUNCH3" 900 -q -lazy -logpts lp4.txt -inputs in_power.txt > new.txt
diff stock.txt new.txt
```

两份输出里的开机步骤应该相同（都有 `CORE2 -> main: reply`，都走到 `ret_boot_stage2`，之后创建的任务也一样），只有行首的指令计数可能差零点几。v17 和原厂固件对比就是这样。详见 [sim/README.md](sim/README.md)。模拟器只覆盖开机，不覆盖拍照、录像、播放和 USB。

## 占用的固件空间

新代码放在原厂固件里下面这几块「没有任何引用的函数」所在的位置：

| 地址 | 大小 | 用途 |
|---|---|---|
| `0x2011e918` | 2052 字节 | 人脸模块加载器、多出的胶片参数、脸部曝光补偿 |
| `0x2011be58` | 1004 字节 | 颗粒的钩子和每种胶片的强度表 |
| `0x2025bb0c` | 1300 字节 | 颗粒和暗角的运算代码 |
| `0x20295888` | 1292 字节 | 「记录中」画面 |

判定它们可用的依据，如实列出：

- **和 v18 出事的那块区域是同一种依据**：扫描整个固件，找不到任何指向它们的分支、地址装载或 32 位数值。这种依据已经被证明不可靠。
- 带这些代码的固件（v16、v17）在一台相机上开机、拍照正常。
- 事后用模拟器让原厂固件开机 9 亿条指令（走完开机第二阶段），监视 v17 改动的全部 21 块较大的区域，主处理器和第二个处理器都没有读取或执行其中任何一块。这只覆盖开机。
- 它们都不在第二个处理器的程序范围（`0x204db204`–`0x204dcf88`）里。

没有做到的：没有正面弄清这几块原本是什么。它们可能只在某些我们没用到的模式下才被使用。

## 刷写

1. 把 `MLAUNCH3` 和 `MLAUNCH8` 复制到 SD 卡根目录；如果要用人脸检测，再把 `FACEDET.BIN` 和 `YUMOD.BIN` 也复制进去。
2. 相机关机，先按住 ADJ ▲，再按住播放键 2–3 秒，出现更新画面后选 Yes。
3. 刷写中不要断电。

## 测试

- `verify_film.py`：独立检查构建出的固件。
- `sim/`：整机开机模拟器（见上）。
- `face/faceev/sim`、`recmsg/fw/sim`、`grain/sim`、`grain/hsim`：各模块在 m32r 模拟器里的测试（假的固件函数放在真实地址上）。`grain/hsim` 需要环境变量 `FWDIR` 指向一次固件构建的输出文件夹；两个 grain 测试跑完后再用 `python check.py out.bin`（需要 numpy）和参考实现逐字节比较；`recmsg/fw/sim` 的整屏比较需要先运行 `gen_runs.py` 生成参考画面（要用 Windows 的 MS Gothic 字体）。
- `face/yumod/hyb/sim/build.sh`：在 m32r 模拟器里跑完整链路（真实加载器代码 → 第一阶段 → 混合模块，假的固件函数），8 个场景共 96 项检查：防崩溃、取帧超时、过时结果、累加器保存、竖拍两个方向（与主机参考实现逐位比较）、旋转自动校准、日志循环、删除保护等。需要你自己提供一张 320×240 8 位灰度测试图 `face/yumod/frame320.raw`（本仓库不附带图片）。
- `face/fdload/build.sh` 同时构建一个测试模块 `FACEDET_TEST.BIN`（画面中央固定一个框）。

## 变砖事故和相关工具

- [docs/v18-brick-lessons.md](docs/v18-brick-lessons.md)：v18 变砖的经过、原因和之后必须遵守的规则。
- [docs/v18-incident/](docs/v18-incident/)：给出错误结论的扫描脚本，和用了那块区域的放置代码说明。
- [sim/](sim/)：整机开机模拟器。刷机前用它把新镜像和上一个正常的镜像并排开机对比。
- [rescue/](rescue/)：调试串口的资料和只听不发的监听脚本（只在模拟里验证过）。

## 许可

- 本仓库代码：MIT（见 `LICENSE`）。
- `face/yunet_asm/ref/yunet_w*.bin`：由 OpenCV Zoo 的 YuNet 人脸检测模型（MIT）量化/微调得到。
- 胶片数据在构建时由你下载的 RawTherapee HaldCLUT（CC BY-SA 4.0）拟合生成，本仓库不包含这些 LUT。
- Ricoh 和 CX3 是理光的商标。本项目与理光无关。

---

## English summary

**Read this first: build v18 of this firmware bricked our camera. Do not trust the AI.** Most of the code, the reverse engineering and the "verification" in this repository were done by AI: Anthropic's Claude, through Claude Code. **The build that bricked the camera, v18, was made by Claude Opus 5.5.** On 2026-12-18 Claude Opus 5.5 built v18 and reported that all checks had passed; it was flashed, and the camera has not booted since and is still not recovered. Claude Opus 5.5 had judged a 5.7 KB block "unused" because nothing in the firmware pointed into it; it was the program of the camera's second processor. Every check it ran tested only its own new code, none tested that the camera still boots. Claude Fable 5.2 took over after the brick; its first diagnosis was wrong too, and its later work (the whole-boot simulation, these documents, the rescue plan) has not been proven on the hardware either. (Which model did which step was checked against the session log.) Do not accept "verified", "safe" or "this space is free" from an AI, including any statement in this repository. The free space used by the other features was judged by the same method (see the table above): they have not failed so far, nothing more. We found no key-based recovery for this camera. Details: [docs/v18-brick-lessons.md](docs/v18-brick-lessons.md).

Custom firmware patches for the Ricoh CX3 (firmware 1.11): film-simulation looks fitted to the RawTherapee HaldCLUTs, a 7-row image-settings menu with a scrolling film list (23 rows), full language list on Japan-region bodies, RAW (DNG) + JPEG, 56 fps live view, +0.5 EV for spot-metered faces, film grain and vignette on stills, and a hybrid face detector: the stock hardware detector keeps tracking while a hand-written M32R assembly YuNet (int8, fine-tuned on grey frames) loaded from the SD card adds the faces the hardware misses to the AF list. The `rec80` option (retro "recording" screen) does not take effect on the real camera. The `more` option (35 films, v18) is disabled: it is the build that bricked the camera.

This repository contains **only our own code**. No Ricoh firmware, decompiled code or firmware data is included. You need your own copy of the 1.11 update (`CX3_FW_DIR`) and the RawTherapee `HaldCLUT.zip`; the builder checks every stock byte it patches. The option set shown in the build section reproduces, byte for byte, the build (v17) that ran on our camera. `sim/` holds a whole-boot simulator written after the brick; compare the stock image and your build in it before flashing. No warranty.
