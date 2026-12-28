# 拿走 ReplayDelta，哪些判断还做得出来？

2026-12-28 · [产品取舍](PROJECT_VISION.md#independence) · [搬运工位](#handoff) · [斜面实测](#incline) · [用两份表复算](#recount)

如果把实验条件、观测和普通脚本交给接手人，他还缺什么？我们先从 AI 预约工作流出发，再换到有物理接触的机械，最后引入外部实验室的测量。**三次对照中，给 AI 编写的普通脚本同样的资料，它也能得到相同的判定。ReplayDelta 额外检出 0 项。** 实验值得带走。是否值得为此单独购买软件，还需要别的证据。

| 对照 | 交给两种工具的依据 | 相符的结果 | 比较单位 |
| --- | --- | ---: | --- |
| 预约 | 各阶段实际排班记录与顾客约定 | 2,496 / 2,496 | 104 条完整记录，每条 24 项 |
| 工位 | 同一批运动轨迹与下游要求 | 675 / 675 | 135 条轨迹，每条 5 道题 |
| 斜面 | 同一批测量与读数约定 | 177 / 177 | 59 次位移判定与两组各 59 次计时判定 |

相符包含双方都判为失败或证据不足。三行分母不同，不汇总成准确率。程序共享输入与部分处理，未安排另一支团队盲验。对照用 [ReplayDelta 0.10.0](https://github.com/bliss-fox/ReplayDelta/tree/4aef49637f43440d0c304c3247641da77bb93600) 的 [`verify`](acceptance.md)。下游问题、位移投影、插值和何时认定缺证都由实验者规定。原生程序核对计划、案例、读数和范围，生成可复算的报告。

## 起点　顾客听到相同的回复，排班结果却不同

在 [PawPilot](https://github.com/siopoo/ai-voice-booking-agent/tree/c70fad985b71715344250ec4b68b66200b0fa038) 的两份同单副本中，助手请顾客回复“确认取消”。照做时预约仍然有效，只回“确认”时却取消了。两次最终文案相同。真正能区分这次结果的是排班库里那一行。

其余样本为 [Shop Voice Agent](https://github.com/annanthpjose96/shop-voice-agent/tree/1d44975ba1d41ccc4ab0465edb7f6cba65c41efb)、[Voice Appointment Agent](https://github.com/RaoYasir8/voice-appointment-agent/tree/2fb13cd81815cf6386a0e0aa019dc2603486d939) 和 [booking-truth](https://github.com/B0yko/booking-truth/tree/927d961fc4081f39827df8b4a6f652b8d7f995e8)。本地的 Qwen3-8B 和 Qwen3.5-9B 接收虚构顾客的文字，应用负责执行，实验从本地 SQLite 或隔离日历读回。没有生产客户、真实电话或线上投递。

104 条完整记录中 48 条达到约定，56 条未达到，另 4 条记录不完整，均保留为未知。用额外 43 行 Python 保存去标识的阶段记录、核验程序和摘要后，52 对交接记录在干净目录中也能复核。规定对话轮数和确认方式会影响结果。未达到实验约定不能直接算作上游缺陷。

<a id="handoff"></a>

## 实验一　慢一点，下一站就接得住吗？

沿用 [Genesis 的搬运夹具](https://github.com/bliss-fox/Genesis/blob/42484168aa2b47b8403061d54526baac5cdad669/tests/test_stage4_automation_ai.py#L204-L423)。先核对历史夹爪 A 的 9 条轨迹，16,809 个采样点的时间、位置和水平速度在归档精度内相符。再让推杆 C 从后面接触推料。看过 A、C 后，增加一个 520 ms 时限，并在运行 D 前约定只把 C 的力从 3.7 N 降至 3.4 N。时限、延迟与触发位置都是探索用假设。

| 方案 | 40 mm 触发观察 | 37 mm 触发观察 | 按时到达 | 40 mm 且按时 | 37 mm 且按时 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Genesis 夹爪 A | 10 | 24 | 9 | 0 | 6 |
| Genesis 推杆 C | 0 | 27 | 27 | 0 | 27 |
| Genesis 推杆 D | 27 | 27 | 0 | 0 | 0 |
| MuJoCo 推杆 C | 4 | 27 | 27 | 4 | 27 |
| MuJoCo 推杆 D | 22 | 27 | 18 | 13 | 18 |

每格的分母是 27。工件密度取标称的 95%、100%、105%，工件和接触它的夹爪或推杆的静摩擦输入取 0.00475、0.005、0.00525，滑动输入取其 0.9 倍，分别跑 1、0.5、0.25 ms 步长。这里只有九种物理组合，不能据此估计现场成功率。A 的搬运力为 15 N，单侧夹持力 18 N。C、D 用相同的 20 N·s/m 阻尼，700 ms 断能。

- **按时到达**取工件质心首次进入 X 为 40–65 mm、Y 为 19–21.5 mm 的矩形，以启动后 520 ms 为上限。
- **运动观察**从质心首次到达所选 X 触发位置开始，逐一尝试 20 至 40 ms 的整数毫秒延迟。每次连续观察 100 ms，含首尾的每个采样点都应在矩形内，向右速度严格大于 100 mm/s。所有延迟都满足，且 800 ms 时 X 严格大于 65 mm，才算通过。
- **触发位置**只改变被动读数。37 mm 是另一份假设。实际传感器若检测前缘、改变反馈或要求改装，下游需重新约定并联机实测。

81 次 Genesis 物理检查通过，针对上述任务的原生状态均为 `not_checked`。另用 MuJoCo 3.17.0 表达两个推杆方案，匹配几何、密度、重力与驱动时序，简化为显式接触对并取较小的滑动摩擦输入。主表使用 `solref="0.004 1"`。两套接触模型未经实物标定。

**最值得量的一次分歧。** 在表外另将步长细化至 0.05 ms。标称密度、静摩擦输入 0.005 的 D 在 Genesis 中 538.60 ms 到达，在 MuJoCo 中把[接触时间常数](https://mujoco.readthedocs.io/en/stable/modeling.html#contact-parameters)分别取 4、8 ms，得到 530.35 和 511.90 ms。预测分居时限两侧。下一步可以对齐启动事件，测这台推杆的到达时刻和重复误差。下面的斜面测量无法回答这道题。

**移除工具的对照。** 普通脚本遍历每个延迟和每个采样点。另一条路径先从重叠窗口的并集提取位置极值、最低速度等读数，再由 ReplayDelta 核对。两者在 252,135 个采样点上形成的 675 个案例判定一致。在同一台电脑的空目录里，普通脚本只读轨迹就能复算。另一个空目录装有 MuJoCo，给它导出的模型、驱动脚本和施力时序，原来的 54 条 MuJoCo 轨迹均可复现。两个引擎之间仍有分歧。

<a id="incline"></a>

## 实验二　如果三种材料都够快，还要测吗？

采用 [GAUGE](https://github.com/Sage-PhysicalAI/GAUGE) 公开的 [斜面实验记录](https://huggingface.co/datasets/InternRobotics/GAUGE-Dataset/tree/033bbe0ecc5283128cae590c447875066847f298/data/rigid/slope%20slider/json) 和 [物性与几何说明](https://huggingface.co/datasets/InternRobotics/GAUGE-Dataset/blob/033bbe0ecc5283128cae590c447875066847f298/metadata/rigid/slope%20slider.json)。在查看轨迹前，先按 [bliss-fox/Genesis 的斜面测试](https://github.com/bliss-fox/Genesis/blob/42484168aa2b47b8403061d54526baac5cdad669/tests/test_stage2_physics.py#L436-L498) 记录预测。使用固定木板、50 mm 方块和 `chrono_bb`，把方块公开的摩擦系数当作接触对的静、动摩擦输入。这里的 Genesis 与 GAUGE 项目所列的同名基线是两个不同的项目。

10° 组的 59 条记录中，58 条在前 0.5 s 内沿斜面采样位移的绝对值均未超过 10 mm。金属第 2 条只有 9 帧，保留未知。30° 组从首帧位置起算，沿斜面向下投影，取通过 100 至 300 mm 区间的时间。按数字文件名排序，各取前 5 条算出该材料的中位数，预测其余记录，共留出 44 条。文件编号不代表采集时间。

| 30° 通过时间，ms | 金属 | 木材 | 塑料 |
| --- | ---: | ---: | ---: |
| Genesis 预测 | 200.25 | 203.82 | 204.27 |
| 前 5 条插值中位数 | 201.24 | 198.03 | 192.97 |
| 留出记录的插值中位数 | 199.39 | 196.86 | 191.25 |
| 留出条数 | 14 | 15 | 15 |

**换了依据，放行清单没变。** 对 44 条留出记录，原预测的平均绝对误差为 7.45 ms。混合 15 条参考记录取中位数，降至 3.46 ms。按材料分别取中位数，降至 1.86 ms。单看金属，误差反而由 1.61 增至 2.31 ms。按线性插值和假想的 220 ms 上限，三种办法都判 44 条通过，没有新增一次放行收益。

**换了问题，试验顺序变了。** 事后改问哪种材料值得先做速度试验，模型首选金属，插值记录支持先试塑料。另取 50、100、150 mm 三个起点和 250、300、350 mm 三个终点，按标称斜面或逐帧木板姿态投影，18 种读法的中位数排序一致。这些读法共用同一批样本。差异小于一帧，只能用于提出下一个假设。

**换了读数约定，证据可能不够。** 陡坡实验每秒采样 30 帧。按线性插值，59 条记录都在时限内。若只把两个越线时刻各自限定在一对相邻帧之间，只有 6 条的最慢可能时间满足时限，53 条跨过时限而无法判断。此区间只考虑帧间时间，未计位置测量误差。两种读法与浅坡位移合计 177 个判断，普通脚本与 C++ 结果一致。物理与实测两组共 28 份报告，均从留存的验收包重新核算过。

<a id="recount"></a>

## 用两份表复算

仓库保留[工位读数](../examples/experiment-study/transfer.csv)和[斜面读数](../examples/experiment-study/incline.csv)。前者来自本次仿真，后者为上述 GAUGE 固定木板记录的派生统计。两表只保留重算主结果所需的数字。核对原始运动、换测量区间、重建传感器或运行新的物理模型，需要回到原始来源。

在仓库根目录用 Python 3 的标准库运行下段代码，无需安装 Genesis、MuJoCo 或 ReplayDelta。

- 工位表的时间均为微秒。已逐条核实每条轨迹中满足位置和速度的采样点构成一个连续区间。各延迟的窗口并集为触发后 20 至 140 ms。这里可用首尾时间检查覆盖，遇到中间有断点的轨迹要逐段检查。
- 斜面表按角度分别填写位移或计时列。浅坡观测不足 16 帧时位移留空，空值不能当作零。陡坡 `frame_gap` 是首次越过两个位置的帧号差，可行通过时间的下界和上界分别为（帧号差 − 1）× 1000/30 ms 和（帧号差 + 1）× 1000/30 ms。

```python
import csv
from collections import Counter
from pathlib import Path
from statistics import mean, median

folder = Path("examples/experiment-study")

def rows(name):
    with (folder / name).open(encoding="utf-8", newline="") as source:
        return list(csv.DictReader(source))

def observe(row, position):
    trigger = int(row[f"trigger{position}_us"])
    return (int(row["first_good_us"]) <= trigger + 20_000
            and int(row["last_good_us"]) >= trigger + 140_000
            and float(row["end_x_mm"]) > 65)

groups = {}
for row in rows("transfer.csv"):
    a, b = observe(row, 40), observe(row, 37)
    t = int(row["arrival_us"]) <= 520_000
    groups.setdefault((row["engine"], row["design"]), []).append(
        (a, b, t, a and t, b and t))
for group, records in sorted(groups.items()):
    print(group, len(records), [sum(column) for column in zip(*records)])

shallow, bracket, steep = Counter(), Counter(), {}
for row in rows("incline.csv"):
    if row["angle_deg"] == "10":
        peak = row["peak_0_5s_mm"]
        shallow["unknown" if not peak else "pass" if float(peak) <= 10 else "fail"] += 1
        continue
    gap = int(row["frame_gap"])
    state = "pass" if (gap + 1) / 30 <= .220 else "fail" if (gap - 1) / 30 > .220 else "unknown"
    bracket[state] += 1
    steep.setdefault(row["material"], []).append(
        (int(row["trial"]), float(row["prediction_ms"]), float(row["interpolated_ms"])))
print(shallow, bracket)
print("Interpolated passes", sum(t <= 220 for batch in steep.values() for _, _, t in batch))

reference, test = {}, []
for material, samples in sorted(steep.items()):
    ordered = sorted(samples)
    reference[material] = [t for _, _, t in ordered[:5]]
    test.extend((material, p, t) for _, p, t in ordered[5:])
    print(material, median(reference[material]), median(t for _, _, t in ordered[5:]))
pooled = median(t for batch in reference.values() for t in batch)
for predictions in ([p for m, p, t in test], [pooled] * len(test),
                    [median(reference[m]) for m, p, t in test]):
    pairs = list(zip(predictions, [t for m, p, t in test]))
    print(len(pairs), round(mean(abs(p - t) for p, t in pairs), 2),
          sum((p <= 220) != (t <= 220) for p, t in pairs))
```

最后三行依次给出原预测、混合中位数、分材料中位数的留出条数、平均绝对误差和与插值判定不符的条数。检出持平无法推断两边维护成本也持平。要回答[独立产品值不值得购买](PROJECT_VISION.md#independence)，还缺同一外部团队的真实取舍、成本和第二次使用。
