# v18 事故的原始材料

这里保存的是造成 v18 变砖的那两样东西，原样留作反面教材。**不要拿它们去判断「哪里是空的」，也不要照着这段放置代码去构建。** 完整经过见 [../v18-brick-lessons.md](../v18-brick-lessons.md)。

## 1. 给出错误结论的扫描：`refscan.py`、`deadscan_fast.py`

`refscan.py` 在原厂镜像里找「可能指向某段地址」的一切：

- 8 / 16 / 24 位的分支指令目标；
- `SETH` 加上后面 12 条指令内的 `OR3` / `ADD3` / 带偏移的读写（装载 32 位地址的常见写法）；
- 任意字节偏移处的 32 位大端数值。

`deadscan_fast.py` 用它扫描每个函数：如果没有任何来自函数外部的引用，就把这个函数列为「无引用」，按大小排序输出。输出的前几名里就有 `0x204db5c8`–`0x204dcc24` 这一段（8 个相邻的函数，共 5724 字节）。

这个扫描本身没有 bug，它回答的问题是「主固件里有没有地址指向这里」，答案确实是没有。错的是我们从这个答案推出的结论。这段代码属于第二个处理器的程序，被整段复制到 `0x00010000` 运行，主固件里只有一个指向整段开头（`0x204db204`）的指针，所以它内部的每个函数在这个扫描里都显示为「无引用」。

运行它需要原厂固件（`CX3_FW_DIR`）和一份函数起始地址表（`film/idx.pkl`，由你自己的反汇编工具生成，本仓库不提供）。

## 2. 用了这块区域的放置代码

v18 的构建脚本里是这样写的（节选）：

```python
# 12-18: unreferenced block 0x204db5c8 .. 0x204dcc24 (8 stock functions, 5724 B; no branch, SETH pair or raw
# 32-bit value at any byte offset of MLAUNCH3 / MLAUNCH8 points into it - scratch deadscan_fast.py)
BIG_FREE = (0x204db5c8, 0x204dcc24)
```

```python
    bp = [big[0]] if big else None

    def balloc(size, align):
        a = (bp[0] + align - 1) & ~(align - 1)
        assert a + size <= big[1], 'big free block full'
        bp[0] = a + size
        return a
    ...
    for i in range(n_hv + n_cm, len(packs)):            # the rest: extra region, with big: BIG_FREE
        if big:
            pack_addr.append(balloc(FP.PACK, 2)); continue
    ...
    if big:
        labels = balloc(4 * n, 4)                        # label pointer array
        ...
        texts = balloc(sum(len(enc_label(nm)) + 1 for nm in names), 2)   # label texts
```

注释里那句「没有分支、SETH 对或 32 位数值指向它」就是全部依据。新增的胶片参数、标签指针表和标签文字从 `0x204db5c8` 开始依次写入，正好盖住了第二个处理器程序的主循环。

本仓库的 `build_films.py` 里保留着 `BIG_FREE` 和这段代码（加了警告注释），`build_film.py` 遇到 `more` 选项会直接报错退出，所以构建不出 v18。

## 当时应该怎么查

用 [../../sim/](../../sim/) 里的模拟器，把这段范围设为监视范围，让原厂镜像开机：

```bash
bash run.sh "$CX3_FW_DIR/MLAUNCH3" 600 -q -lazy -inputs in_power.txt -w 204db5c8:204dcc23
```

输出末尾会列出：

```
== watch hits by the second processor (16-byte groups): 359
   READ  204db5c8 by core2 pc 204db224 first at its icount 0 x8
   READ  204db5d0 by core2 pc 204db224 first at its icount 0 x16
   ...
```

也就是第二个处理器一启动就把这段地址逐字节读走了（复制到它自己的内存）。这一条就足以否定「没人用」。

注意这个检查也有前提：模拟必须真的走到会用这段地址的那一步。开机时不用、拍照或录像时才用的区域，开机模拟是看不出来的。
