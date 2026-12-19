# v18 刷机变砖：事故记录和教训

2026-12-18，我们把自制固件的第 18 版（v18）刷进了一台理光 CX3，相机从此开不了机。这份文档如实记录发生了什么、为什么之前的检查没有拦住，以及之后必须遵守的规则。写出来是为了让改这类固件的人不要重复同一个错误。

> **v18 的固件文件没有发布。** 本仓库的构建代码里保留了 v18 的那部分（`more` 选项）以便对照，但已被禁用，执行会直接报错。
>
> **这里说的「我们」主要是 AI（Anthropic 的 Claude）。** 判断那块区域可用、写 v18 的代码、做检查、报告「全部通过」的是 Claude Opus 5.5，人是按它的结论刷的机。出事后接手分析的是 Claude Fable 5.2，下面「错误三」是它犯的，这份文档也是它写的。所以第一条教训是：不要因为 AI 说验证过了就相信。
>
> **截至 2026-12-19，这台相机还没有修好。** 文末「现状」一节会在有结果后更新。

## 一句话总结

我们把新数据写进了一块「全固件找不到任何引用」的区域，以为它没人用。实际上那是相机**第二个处理器的程序**，开机时被整段复制到别的地址运行，所以主固件里没有任何指向它内部的地址。程序被覆盖后，第二个处理器不再应答，主固件的开机流程卡在这一步，后面的模块全部没有初始化。

## 经过

- v17 在相机上工作正常。
- v18 = v17 + 12 种新胶片（列表共 35 行）+ 每行带一个中文用途提示（例如「Velvia 风景」）。新数据放不进原来用的空位，需要再找一块地方。
- 我们扫描了两个固件文件，找到一块 5724 字节的区域（主固件地址 `0x204db5c8`–`0x204dcc24`，里面是 8 个没有任何调用者的函数），把其中约 2 KB 用来放新的胶片参数、标签表和文字。
- 刷写正常完成。之后开机：镜头伸出，屏幕不亮，所有按键没有反应，USB 连电脑也识别不到，再按电源键镜头不缩回。任何开机方式都一样，包括进入固件更新画面的组合键。

## 根本原因

事后用整机开机模拟查清的（见下文「之后补做的事」）：

1. `0x204db204`–`0x204dcf88` 是一整段给第二个处理器用的程序。开头是一小段启动代码，把后面的 `0x1d3c` 字节复制到第二个处理器自己内存的 `0x00010000`，然后跳过去执行。
2. 这段程序是按 `0x0001xxxx` 的地址链接的。主固件里只有一个指向**整段开头**的指针，没有任何分支或指针指向它的内部。我们覆盖的那块正好从它的主循环开始。
3. 开机第二阶段按一张固定的表依次初始化模块：机械（镜头）→ 第二个处理器 → 中间件 → 文件系统 → 库 → 管理 → 屏幕显示 → 应用 → 网络 → 调整数据。任何一项失败，整个循环就结束。
4. 第二个处理器那一项会启动它并等它应答，最多等 30 秒。v18 里它的程序已经被数据覆盖，永远不应答，于是这一项失败，后面所有模块都没有初始化。

这正好对应相机的表现：镜头已经伸出（机械部分排在前面，已完成），屏幕、按键、存储卡、USB 全都没有（都排在后面）。硬件本身没有损坏，闪存里其余内容也完好，但主程序走不到任何能重新刷机的地方。

## 之前的检查为什么没拦住

**错误一：把「找不到引用」当成了「没人用」。** 扫描检查的是：两个固件文件里有没有分支指令、成对的地址装载指令、或任意字节偏移处的 32 位数值指向这块区域。结果一个都没有，我们就判定它是废弃代码。但被整段复制到别处运行的代码，本来就只有「整段的起点」这一个引用。没有引用只说明我们不知道它是什么，不说明它没用。

当时其实有两个明显的警告信号，都被忽略了：

- 一台量产相机的固件里有将近 6 KB、8 个函数完全没人调用，这本身就不正常。
- 这些函数里的调用目标和数据地址都是 `0x0001xxxx`，不在主固件的地址范围内。这正是「这段代码要搬到别处运行」的特征。

**错误二：只验证了自己改的部分。** 刷机前做过的检查有：用改过的脚本重建 v17，结果逐字节相同；从镜像里读回所有表（35 个标签、指针表等）；在模拟器里对全部 28 种胶片跑读取参数的代码，色调曲线和色彩表逐位正确；颗粒效果的模拟 22 项全过；校验和正确。这些全部通过，全部只回答了「新功能对不对」，没有一项回答「固件其余部分还能不能正常开机」。

**错误三：事故后的第一次分析又错了。** 我们一度认为第二个处理器只在人脸检测和拍摄时才启动，所以用播放键开机应该能避开它、进入更新画面。这个判断也只是读了部分代码得出的，实际上它在每次开机的固定步骤里就启动。这让我们白白试了一轮按键组合。

**更根本的一条：没有退路就刷了机。** 在此之前我们已经刷过十几个版本，从来没有确认过「主程序坏了以后怎么恢复」。固件更新画面是主程序的一部分，主程序起不来它就不存在。官方更新包里也没有开机引导程序和备用程序，无法事先研究它们。

## 之后必须遵守的规则

1. **「没有引用」不是证据。** 只有正面知道一块区域是什么（例如已确认的填充字节、被自己之前的补丁替换掉的表、用执行记录证明走不到的代码），才能占用它。说不清它是什么的区域一律不动。
2. **专门找「搬到别处运行的代码块」。** 特征是代码里的绝对地址落在它自己所在范围之外。发现一段就要找出整段的复制范围（复制循环、长度常数、装载表），整个范围都禁用。本固件里 `0x204db204`–`0x204dcf88` 永久禁用。
3. **刷机前必须对最终镜像做整机开机模拟，并和上一个已知正常的版本对比。** 逐一列出每个被改动的字节范围在开机过程中被谁读取或执行；模拟没有覆盖到的部分要明确写出来，不能当作通过。只检查自己写的补丁不算验证。
4. **先有恢复手段，再刷第一版。** 动手之前要弄清楚主程序损坏后还有什么能用（引导程序、备用程序、调试串口、厂商的恢复流程），并且最好实际验证过一次。没有恢复手段的设备，每一次刷写都要按「可能再也修不好」来评估。
5. **新数据优先放在固件外面。** 例如放在存储卡上、运行时再读（本项目的人脸检测模块就是这样做的，并且带有出错后自动回退的保护）。放在卡上的东西出错，删掉文件就能恢复；写进固件的东西出错，可能就没有下一次了。
6. **改动的收益要配得上风险。** 这次只是多加 12 种胶片和中文提示，却为此启用了一块从未用过的新区域。这种功能应该等在已验证的空间里放得下时再做，或者干脆不做。

## 之后补做的事

- 写了一个整机开机模拟器（CPU、中断、定时器、电源单片机的通信、按键输入，以及作为第二个 CPU 实例运行的第二个处理器），让 v17 和 v18 的完整镜像并排开机。v17 约在 4.5 亿条指令处通过第二个处理器那一步并完成全部初始化；v18 在同一步超时。也就是说，**如果刷机前就做了这项对比，这次事故可以避免。**
- 模拟还表明第二个处理器在 v18 下只是在自己的内存里反复出错，没有写坏别的地方。
- 模拟器在 [../sim/](../sim/)。它的局限：没有模拟存储卡、闪存写入、屏幕、USB 和图像传感器；CPU 部分只和 GNU 模拟器做过对比，没有和真实芯片对比。
- 出错的那个扫描脚本和放置代码原样保存在 [v18-incident/](v18-incident/)，救砖用的串口资料和监听脚本在 [../rescue/](../rescue/)。

## 现状（2026-12-19）

- 相机仍然开不了机。
- 没有找到任何靠按键就能恢复的办法。官方更新说明里没有恢复流程。我们分析了同一平台另一款机型的引导程序（它的官方更新包里带有引导程序），它在冷启动时不读任何按键，只读一个电路板上的引脚。CX3 的引导程序拿不到，这一点对 CX3 只是类推，没有证实。
- 模拟显示，卡死状态下主固件的调试串口仍然在工作（38400 波特率，开机约 2 秒后会自己输出启动信息），并且有重启到备用程序、从存储卡更新的命令。**这只在模拟里验证过，还没有在真机上试。** 计划是拆机后在主板上找到串口测试点再试；找不到或行不通的话只能送修。

## English summary

On 2026-12-18 build v18 of this custom firmware (never published here) bricked a Ricoh CX3. To store 12 more film packs and Chinese labels we placed about 2 KB of data into a 5.7 KB block of the main firmware (`0x204db5c8`–`0x204dcc24`) that looked dead: eight functions with no caller, and no branch, address-load pair or raw 32-bit pointer into the block anywhere in the two firmware files.

The block was not dead. `0x204db204`–`0x204dcf88` is the program of the camera's second processor. A small stub copies it to `0x00010000` in that processor's own memory and runs it there, so the main firmware only references the start of the blob, never its inside. Boot stage 2 initialises modules from a fixed table (mechanics, second processor, middleware, file system, ..., OSD, application); the second-processor step waits up to 30 s for a reply, fails, and ends the loop. Result: lens out, dark LCD, no keys, no card, no USB in every start mode. The update screen is part of the main program, so it is gone too.

Why the checks missed it: (1) "no reference found" was treated as proof of free space, while the warning signs (kilobytes of uncalled code, absolute targets at `0x0001xxxx` outside the main image) were ignored; (2) every pre-flash test exercised only the new code (table read-back, emulation of the patched routines, checksum), none asked whether the rest of the firmware still boots; (3) no recovery path existed before flashing.

Rules now in force: occupy a region only with positive knowledge of what it is; hunt for relocated blobs and ban their whole copy range; simulate the whole boot of the exact image against the last known-good one before any flash and state what the simulation does not cover; have a tested recovery path before the first flash; prefer data on the SD card over data in the firmware; do not open new firmware regions for minor features.

Status on 2026-12-19: the camera is still bricked. No key-based recovery was found. A whole-boot simulator written afterwards reproduces the hang (v17 passes the step, v18 times out) and shows the firmware's debug serial console still alive in the hung state; recovery through it has only been simulated, not yet tried on the hardware.
