# 整机开机模拟器

这是 v18 变砖事故之后才写的工具（经过见 [../docs/v18-brick-lessons.md](../docs/v18-brick-lessons.md)）。它把一份完整的 `MLAUNCH3` 从复位开始执行，看开机流程能不能走完。用途只有一个：**刷机前，把要刷的镜像和上一个已知正常的镜像并排跑一遍，对比开机过程。**

本目录只有我们自己写的代码，不含任何固件内容。运行时需要你自己的固件文件。

## 文件

| 文件 | 内容 |
|---|---|
| `m32r_core.c/.h` | M32R 指令级 CPU 内核（基本指令集 + M32Rx + M32R2，大端），只有 CPU，没有外设 |
| `loadimg.c/.h` | 读取更新文件的容器格式，把各段放进内存 |
| `cam.c` | 相机的系统模型：引导 ROM 的陷阱调用、按需装载各段、中断控制器和 1 ms 定时器、A/D、电源单片机的通信、按键输入、调试串口，以及作为第二个 CPU 实例运行的第二个处理器 |
| `rules.txt` `asio.txt` `in_power.txt` `in_update.txt` | 外设模型的数据：寄存器读取规则、电源单片机的应答、开机时按住的输入 |
| `lp4.txt` `lp5.txt` | 记录点（地址 + 我们起的名字），用来在输出里显示开机走到了哪一步 |
| `uart1.txt` `uart_up.txt` `uart_raml.txt` `hle_bkup.txt` | 往调试串口输入命令的例子 |
| `coretest.c` `difftest.py` `mutation_check.py` `loadcheck.py` `run_tests.sh` `gnu_bugs/` | CPU 内核和装载器的测试 |

## 构建和运行（Linux 或 WSL）

```bash
sh build.sh
export CX3_FW_DIR="/path/to/CX3 Update/Firmware rel 1.11"     # 原厂 1.11，用来取默认的调整数据块

# 正常的镜像：大约 4.5 亿条指令处通过第二个处理器那一步，之后完成所有模块的初始化
bash run.sh /path/to/good/MLAUNCH3 600 -q -lazy -logpts lp4.txt -inputs in_power.txt

# 要刷的镜像：用同样的参数再跑一遍，对比两份输出
bash run.sh /path/to/new/MLAUNCH3 600 -q -lazy -logpts lp4.txt -inputs in_power.txt
```

`run.sh <MLAUNCH3> <百万条指令数> [其他选项]`。输出里每行开头是当时已执行的指令数（百万条）。要看的是开机第二阶段这一段：

```
[  445.8M] boot_stage2(...)
[  446.8M] load_section(e,...)                      <- 轮到第二个处理器
[  446.9M] CORE2 started at 204db204 ...
[  447.0M] CORE2 -> main: reply 00000000 ...        <- 它应答了
[  447.0M] load_section(3,...)                      <- 后面的模块继续装载
...
[  449.3M] ret_boot_stage2 = 0
```

原厂固件和 v17 都是这样。v18 的输出里 `CORE2 started` 之后没有 `CORE2 -> main: reply`，也没有后续的 `load_section`，一直等到约 52 亿条指令：

```
[ 5246.9M] CORE2 stopped by main (pc 2010b2f2); core2 was at pc 00010030 after 4800040000 insns
```

（跑 v18 这种情况要把指令数设到 5400 以上，约需两分钟。）

`cam` 的主要选项：

- `-n <M>` 运行多少百万条指令；`-q` 减少输出；`-lazy` 各段在第一次用到时才装载（和真机一致）
- `-logpts <文件>` 记录点；`-inputs <文件>` 开机时的输入状态；`-rules`、`-asio` 外设模型数据
- `-w lo:hi`、`-wf <文件>` 监视一段地址范围：主处理器和第二个处理器谁读、谁写、谁执行，结果列在输出末尾。**检查「这块区域是不是真的没人用」就用它**
- `-uart <文件>` 在指定时刻往调试串口输入一行文字（每行 `<百万条指令数> <文字>`）
- `-hle <文件>` 强制某个地址的函数直接返回指定值
- `-mode <n>` 引导 ROM 传入的启动方式（1 主程序，2 备用程序，3 从内存装载）
- 环境变量 `NOPRINTHLE=1`：不替换打印函数，让真实的串口输出路径运行

## 没有模拟的部分

存储卡、闪存写入、屏幕、USB、图像传感器、镜头电机都没有模拟。开机流程里依赖这些的步骤，要么靠 `rules.txt` 里的固定应答通过，要么根本没有执行到。**模拟通过只说明「开机流程能走到和上一个版本同样的位置」，不说明功能正确。** 模拟没有覆盖的改动仍然要单独验证，并且在刷机前明确写出来。

引导 ROM、引导程序和备用程序不在更新文件里，所以也无法模拟；`reboot` 之后发生什么只能推断。

## CPU 内核的验证

`run_tests.sh`（需要 m32r-elf 工具链和 GNU 模拟器 `m32r-elf-run`）做这些事：

- 自测：GNU 模拟器没有的功能。
- 差分测试：随机生成程序，逐条指令和 GNU 模拟器比较寄存器和内存。
- 译码测试：全部 16 位指令编码和一批 32 位编码，逐个和 GNU 模拟器比较「是否合法」和执行结果。
- 装载器：和一份独立的 Python 实现比较装载结果。
- 测试本身的检查：往内核里逐个植入错误，确认测试能发现。
- `gnu_bugs/`：GNU 模拟器自身偏离手册的几处行为（例如带 EVB 的地址异常向量、并行槽里的 trap）。这几处内核按手册实现，用 `--compat` 才和 GNU 模拟器一致。

还有一组测试是用真实固件的函数做对比（`CX3_SIM_IMAGE` = 展开后的主程序镜像，`CX3_SIM_FUNCS` = 含函数地址列表的文本），这两个文件不能公开，没有设置时跳过。

2026-12-19 用 `run_tests.sh quick` 跑的结果：400 个随机程序（约 32 万条指令）、21304 个指令编码、5296 个真实固件函数，全部一致；植入的 10 个错误全部被发现。

局限：差分测试的参照物是 GNU 模拟器，不是真实芯片。GNU 模拟器不支持或做错的部分（上面那几处）只能按手册推断。

## English summary

A whole-boot simulator for the CX3 main firmware, written after the v18 brick: an instruction-level M32R core (`m32r_core.c`), a loader for the update-file container (`loadimg.c`) and a system model (`cam.c`: boot-ROM traps, lazy section loads, interrupt controller and tick, power-microcontroller link, key inputs, debug serial console, and the second processor as a second CPU instance). Run the last known-good image and the new image with the same options and compare the boot traces before any flash; use `-w` / `-wf` to see who reads, writes or executes a byte range. Not modelled: SD card, flash writes, LCD, USB, sensor, lens motors, and anything outside the update file (boot ROM, monitor, backup program). A passing run means "boots as far as the previous build", not "works". No firmware content is included; set `CX3_FW_DIR` to your own stock 1.11 files.
