[ReplayDelta](../README.md) / 实验复现

# 只改一个条件，重复一次

三个 C++20 小程序分别构建，另有一个只需要 Python 的 SQLite 实验。可以只读[联合实验的输出](cross-check/result.txt)，也可以从这里独立复现。

## 先做一个不用编译的实验

在仓库的 `experiments` 目录运行。SQLite 测试只使用标准库。脚本在自身目录创建临时库，主动让子进程在两个指定位置退出，结束后重新生成 `sqlite-check/result.txt`。如要保留检出的记录，可先复制脚本到单独的空目录。

```powershell
python -B sqlite-check/check_sqlite.py
```

预期 A 加 10，B 加 7，C 加 4。再次提交 B 时应拿到它最初的累计值 17，当前总值仍是 21。把同一 B 的载荷改成 8 应触发冲突。参考[本次 10 次记录](sqlite-check/result.txt)。

## 再做 C++20 联合实验

验证环境为 Windows x64、Visual Studio 2022 Build Tools（MSVC 19.44）、CMake 3.31.6、Python 3.13.14。使用能调用 CMake 的 PowerShell，当前目录仍为 `experiments`。

1. [依赖清单](dependencies.json)列出 MCAP、Liquibook 和 SPSCQueue 固定提交的 38 份源码与许可文件。检出仓库时不附带上游源码。检查清单后用 [prepare.py](prepare.py) 取回这些文件，按去除 UTF-8 BOM 后的 SHA-256 核验。已有同样目录结构时可以用 `python prepare.py --local <目录>` 替代下载。
2. 编译选择的探针。请在构建目录执行，探针会自行生成测试归档，避免改写仓库里的样本。

```powershell
python prepare.py --download
cmake -S cross-check -B build/cross -G "Visual Studio 17 2022" -A x64
cmake --build build/cross --config Release
Push-Location -LiteralPath build/cross
try {
    & .\Release\probe.exe
} finally {
    Pop-Location
}
```

核对 [cross-check/result.txt](cross-check/result.txt) 的两处 `position=1`。一次指第一个输入，另一次指第一笔成交。两边实际成交的总数量和终盘都相同。[归档样本](cross-check/cross.mcap)供单独查看。

## 换一组实验

把上面的源目录和构建目录**一起换掉**。不同探针同名，使用独立构建目录。

| 源目录 | 构建及运行目录 | 检查点 |
| --- | --- | --- |
| [smoke](smoke/) | `build/smoke` | [关掉消息索引后的读取诊断](smoke/run.log) |
| [liquibook-check](liquibook-check/) | `build/book` | [同价先后、部分成交与撤单](liquibook-check/result.txt) |

本机在 Liquibook 的 `order_book.h` 未知回调分支观察到 MSVC C4834 告警。这里的正常用例没有覆盖该分支。MCAP 使用未压缩样本。SQLite 的单写者事务实验与撮合实验分开运行，未覆盖断电、多写者或外部副作用。

[四组实验对设计的影响](../docs/engineering-notes.md) · [选型与上游版本](../docs/research.md)
