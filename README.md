# Ricoh CX3 自制固件（固件 1.11 补丁）

给理光 CX3（固件 1.11）用的自制固件。本仓库**只包含我们自己写的代码**：构建脚本、补丁、在相机上运行的人脸检测模块（M32R 汇编和 C）以及测试。**不含**理光原厂固件、反编译代码或任何原厂数据。构建时需要你自己的原厂固件文件，构建脚本会逐字节核对原厂内容，不对就停止。

> **风险提示**：刷写自制固件可能让相机变砖。本项目不提供任何担保，只适用于 CX3 固件 1.11。只有在你接受这个风险时才使用。
>
> 这不是客套话：我们自己的一台 CX3 就在 2026-12-18 被一个未发布的版本刷成了砖，至今没有修好。经过和教训见 [docs/v18-brick-lessons.md](docs/v18-brick-lessons.md)。

## 功能

| 构建选项 | 功能 |
|---|---|
| （总是） | 5 种图像模式换成胶片风格：Velvia 50、Provia 100F、Astia 100F、Tri-X 400、Ektar 100（由 RawTherapee Film Simulation HaldCLUT 拟合成相机自己的色调曲线和色彩矩阵）；B&W(TE) 改为彩色 + 柔和锐度 |
| `lv` | 实时取景 56 fps（原厂 29.4 fps） |
| `menu` | 「图像设置」菜单增加到 7 行 |
| `lang` | 日本地区机身也能选全部语言（包括中文） |
| `raw` | 画质 N 时同时记录 RAW (DNG) + JPEG |
| `packs` | 可滚动的胶片列表：15 种胶片（Portra 160/400/800、Superia、Velvia、Acros、HP5、Pola 672 等），每种自带色调曲线和 24 色相增益（需要 `menu` 和 `lang`） |
| `fdload` | 人脸检测扩展：从 SD 卡加载人脸检测模块（见下） |

### 混合人脸检测（`fdload` + SD 卡上的模块）

脸部优先对焦时，原厂硬件检测器继续负责实时跟踪；SD 卡上的模块在后台用 **YuNet**（手写 M32R 汇编、int8、在灰度相机画面上微调过的权重）每约 0.4 秒检测一次。硬件漏掉的脸会加入对焦列表，因此也参与原厂的对焦、人脸测光和人脸框显示。

- 竖拍（±90°）：根据相机的方向传感器把画面转正再检测。旋转方向会自动校准，确认后写入卡上的 `FACEROT1.BIN` / `FACEROT2.BIN`；未确认的方向不会加脸。
- 超过 0.6 秒的检测结果直接丢弃；脸框对应的画面超过 0.8 秒就不再使用。
- 防崩溃：首次使用前写 `FACEDET.TRY`，3 次检测成功后写 `FACEDET.OK`。有 TRY 没有 OK（上次失败）时自动用原厂检测。
- 开关（卡根目录放文件）：`FACEDET.OFF` = 原厂检测；`FACEDET.SW` = 纯软件模式（只用 YuNet）。
- 日志：`FDLOAD0.TXT`（加载）、`HYBRIDn.TXT`（每 30 次检测一个，最多 5 个）、`DUMPn.RAW`（硬件和 YuNet 结果不一致时的检测输入图，最多 8 张）。

## 需要准备

1. **原厂固件 1.11**（理光官网下载的更新包，解压后的 `MLAUNCH3` 和 `MLAUNCH8`）。用环境变量 `CX3_FW_DIR` 指向这个文件夹，或者放到仓库里的 `stock/` 文件夹。
2. **RawTherapee Film Simulation Collection** 的 `HaldCLUT.zip`（CC BY-SA 4.0，RawTherapee 网站下载）。
3. Python 3 + numpy + Pillow。
4. 人脸模块需要 **m32r-elf 交叉工具链**（binutils + gcc，以及测试用的模拟器 `m32r-elf-run`），默认路径 `~/m32r/tc/bin/m32r-elf-*`（Linux 或 WSL）。

## 构建

```bash
# 1. 人脸模块（Linux / WSL）
bash face/yunet_asm/build_m32r.sh        # YuNet 汇编库
bash face/fdload/build.sh                # 固件内的加载器（fdload 选项需要它的输出）
bash face/yumod/boot/build.sh            # -> FACEDET_BOOT.BIN（卡上改名为 FACEDET.BIN）
bash face/yumod/hyb/build.sh             # -> YUMOD_HYB.BIN（卡上改名为 YUMOD.BIN）

# 2. 固件
export CX3_FW_DIR="/path/to/CX3 Update/Firmware rel 1.11"
python build_film.py HaldCLUT.zip out lv menu lang raw packs fdload
python verify_film.py out menu lang raw packs fdload     # 每个改动的字节都必须在允许的位置，校验和正确
```

输出在 `out/CX3 Update/Firmware rel 1.11/`。构建时会核对每一处原厂字节；原厂文件不对就停止。

## 刷写

1. 把 `MLAUNCH3` 和 `MLAUNCH8` 复制到 SD 卡根目录；如果要用人脸检测，再把 `FACEDET.BIN` 和 `YUMOD.BIN` 也复制进去。
2. 相机关机，先按住 ADJ ▲，再按住播放键 2–3 秒，出现更新画面后选 Yes。
3. 刷写中不要断电。

## 测试

- `verify_film.py`：独立检查构建出的固件。
- `face/yumod/hyb/sim/build.sh`：在 m32r 模拟器里跑完整链路（真实加载器代码 → 第一阶段 → 混合模块，假的固件函数），共 39 项检查：防崩溃、取帧超时、过时结果、累加器保存、竖拍两个方向（与主机参考实现逐位比较）、旋转自动校准等。需要你自己提供一张 320×240 8 位灰度测试图 `face/yumod/frame320.raw`（本仓库不附带图片）。
- `face/fdload/build.sh` 同时构建一个测试模块 `FACEDET_TEST.BIN`（画面中央固定一个框）。

## 变砖事故和相关工具

- [docs/v18-brick-lessons.md](docs/v18-brick-lessons.md)：v18 变砖的经过、原因和之后必须遵守的规则。
- [docs/v18-incident/](docs/v18-incident/)：给出错误结论的扫描脚本和用了那块区域的放置代码，原样保留作反面教材。
- [sim/](sim/)：整机开机模拟器。刷机前用它把新镜像和上一个正常的镜像并排开机对比。
- [rescue/](rescue/)：调试串口的资料和只听不发的监听脚本（只在模拟里验证过）。

## 许可

- 本仓库代码：MIT（见 `LICENSE`）。
- `face/yunet_asm/ref/yunet_w*.bin`：由 OpenCV Zoo 的 YuNet 人脸检测模型（MIT）量化/微调得到。
- 胶片数据在构建时由你下载的 RawTherapee HaldCLUT（CC BY-SA 4.0）拟合生成，本仓库不包含这些 LUT。
- Ricoh 和 CX3 是理光的商标。本项目与理光无关。

---

## English summary

Custom firmware patches for the Ricoh CX3 (firmware 1.11): film-simulation looks fitted to the RawTherapee HaldCLUTs, a 7-row image-settings menu with a 15-film list, full language list on Japan-region bodies, RAW (DNG) + JPEG, 56 fps live view, and a hybrid face detector: the stock hardware detector keeps tracking while a hand-written M32R assembly YuNet (int8, fine-tuned on grey frames) loaded from the SD card adds the faces the hardware misses to the AF list (portrait ±90° with self-calibrating rotation, crash guard, logs).

This repository contains **only our own code**. No Ricoh firmware, decompiled code or firmware data is included. You need your own copy of the 1.11 update (`CX3_FW_DIR`) and the RawTherapee `HaldCLUT.zip`; the builder checks every stock byte it patches. Flashing custom firmware can brick the camera (it happened to us with an unpublished build: see [docs/v18-brick-lessons.md](docs/v18-brick-lessons.md)). No warranty. Build steps are listed above (Python 3 + numpy + Pillow; m32r-elf toolchain for the face modules).
