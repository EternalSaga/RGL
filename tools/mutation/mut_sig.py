#!/usr/bin/env python3
"""mut_sig.py —— 插件「构建签名」的**唯一实现**（stdlib only）。

签名 = 插件源 + 接口头 + 被测模块源三者**内容**的哈希（不含路径 ⟹ 副本可互认）。
算法沿用已验证的 spike 版本，逐字节对齐 `sha256sum < file` 的拼法：

    acc = "".join(sha256(bytes) + "  -\\n" for file in sources)   # 每行 = "<hex64>  -"
    sig = sha256(acc)[:16]

它回答的问题只有一个：**.so 是不是由我现在看到的那几份源码编出来的**。
 · CMake 构建期调本脚本生成 `mut_sig_generated.h`（烧进 .so）；
 · mutate.py 每轮跑宿主前**当场重算**并作为 argv[2] 传进去；
 · 宿主比对不符 → 退出码 200 硬失败。
于是「改了源码但没重编插件」不会表现成"套件全绿"，而是表现成一次可归因的失败。
（skill rgl-test-discipline「陈旧二进制」的机制化；规则只住这一个文件，别处不许重列。）

用法：
    mut_sig.py --sources A B C                 # 打印签名
    mut_sig.py --sources A B C --out hdr.h     # 生成头（内容没变则不写，避免无谓重编）
"""
import argparse
import hashlib
import os
import sys

SIG_HEX_LEN = 16  # 16 个十六进制位 = 64 bit：够用且能一眼抄进日志/台账


def sources_signature(paths):
    """按给定顺序对每份源码取内容哈希，再哈希一次拼接结果；返回前 16 位十六进制。"""
    acc = b""
    for p in paths:
        with open(p, "rb") as f:
            acc += (hashlib.sha256(f.read()).hexdigest() + "  -\n").encode("ascii")
    return hashlib.sha256(acc).hexdigest()[:SIG_HEX_LEN]


HEADER = """// mut_sig_generated.h —— 构建期由 tools/mutation/mut_sig.py 生成，**勿手改、勿另立规则**。
// 内容 = 插件源 + 接口头 + 被测模块源的内容哈希；宿主比对它，不符即硬失败（跑了旧 .so）。
#pragma once
#define MUT_SIG_STRING "{sig}"
"""


def write_header(out_path, sig):
    """内容没变就不写：否则每次 cmake --build 都会把插件 TU 白白重编一遍。"""
    body = HEADER.format(sig=sig)
    if os.path.exists(out_path):
        with open(out_path, "r", encoding="utf-8") as f:
            if f.read() == body:
                return False
    with open(out_path, "w", encoding="utf-8") as f:
        f.write(body)
    return True


def main(argv=None):
    ap = argparse.ArgumentParser(description="插件构建签名（唯一实现）")
    ap.add_argument("--sources", nargs="+", required=True, help="按顺序参与哈希的源文件")
    ap.add_argument("--out", help="生成头路径（省略 = 只把签名打到 stdout）")
    args = ap.parse_args(argv)
    missing = [p for p in args.sources if not os.path.isfile(p)]
    if missing:
        sys.stderr.write("mut_sig.py: 缺源文件，无法计算签名（**不许**退化成'签名跳过'）: "
                         + ", ".join(missing) + "\n")
        return 1
    sig = sources_signature(args.sources)
    if args.out:
        wrote = write_header(args.out, sig)
        sys.stderr.write("mut_sig: %s sig=%s\n" % ("写入" if wrote else "未变", sig))
    print(sig)
    return 0


if __name__ == "__main__":
    sys.exit(main())
