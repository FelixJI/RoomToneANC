# 合成数据预演台架记录与现场功率复算

对应 #44，交付 #8 AC1 所需的纯离线计算。只用合成数据在内存或临时目录演练，不连接设备、不采放、不读取现场数据，不改动[测量记录表](measurements.csv)。实测与独立复算仍由 #8 负责；本工具的任何结论都是模拟结果，不代表实机、台架或现场通过。

## 1. 功率复算（AC1）

根目录运行 `python3 -m host.evaluate recompute 记录.csv`，或用 `-` 从 stdin 读取。输入沿用原表头，每行一组关–开–关记录：

- 对窄带和 80–200 Hz 宽带分别计算 Poff = (P前 + P后) / 2，Δ = 10·log₁₀(Poff / Pon)。正号表示改善。前 1、开 0.25、后 1 得 +6.02 dB；宽带 1、0.5、1 得 +3.01 dB。`--unit db` 时先以 10^(L/10) 转回线性功率，单元格带 `dB` 后缀也会转换。
- 零值、触底、空值、nan、inf 仅使该组无效；开启窗为零时只说明"仅报测量下限"，不给数值。任何无效组保留在报告中并列出原因，不删除。
- 无效判定：增益未固定、保护触发、掉块数 >0、有效时长每段不等于 20 s、中心频率不在 95–105 Hz 或不等于两段关闭窗峰频均值（允许 0.05 Hz 舍入）、关前关后主峰频差 >0.2 Hz、目标窄带两段关闭窗电平差 >2 dB、突出度 <10 dB。所有阈值取等号算通过，仅用 1e-9 吸收浮点误差。
- 记录中已填的衰减值与复算相差超过 0.01 dB 时标“衰减记录不符”，可发现符号写反。记录标“有效”而复算无效时会提示矛盾。记录标“无效”或 invalid、无效原因非空、未知有效性值均不得计为有效。有效性留空时按数值判定，英文 valid 和 invalid 不区分大小写。
- 输入拒绝：空输入、缺列、重复表头、未知列、含身份/绝对时间/位置/音频关键词的敏感列、列数与表头不符的行、缺失的组键及无法解析或同点混用的横移。功率、峰频等读数无法解析时保留该组并标无效。带引号的跨行字段保留换行，避免把不同的提交或有效性拼成相同内容。拒绝时不回显单元格内容、配置值或文件路径。无法安全汇总时仍提示先停测核对，退出码为 1，不签出结论。


## 2. 分组与 V3/V4 汇总（AC2）

板型、固件提交、校准代号、音量档、测点、事件代号、组号共同构成组键。同一次输入出现两种以上板型、固件提交、校准代号或音量档时整批拒绝（`拒绝混用: N 种配置, 差异列: …`），组键完全相同的行为重复组，全部标无效。不同测点、事件或组号始终是不同组。

`summarize` 按测点列出每组结果、有效组数、独立事件数、中位数、最差组、无效原因与缺证据，并给出全局最差测点。默认目标点 P0，邻点 PL、PR、P1。

| 测点 | 有效组的数值要求（模拟） | 失败与停测条件 |
| --- | --- | --- |
| 目标 | ≥3 有效组、跨 ≥2 事件，窄带中位数 ≥6 dB 且每组 ≥3 dB | 窄带中位数 <6 dB 或单组 <3 dB 判 V3 失败。宽带增噪 >3 dB 要停测复核，单独出现时为 `EVIDENCE_MISSING`，不计作 V3 失败 |
| 邻点 | ≥3 有效组，各组窄带与宽带增噪均 ≤3 dB | 任一频带增噪 >3 dB 标 `V4增噪>3dB` |

结论只有三种：`FAIL`、`EVIDENCE_MISSING`、`SIMULATED_PASS`，整体取最差。合成验证包含合格样例、邻点增噪、中位数与单组边界、样本不足、单事件、重复组、混用配置以及失败组保留，全部用手算常量对照。

### 先看是否要停测，再看有效组

[#74](https://github.com/FelixJI/RoomToneANC/issues/74) 在文本开头提示下一步。JSON 用 `action` 和 `next_step` 给出相同建议，`verdict` 保留模拟证据结论。命令退出码 0 只说明计算完成。指定文件输出时，停测提示也会发送到标准错误，即使文件写入失败也能看到。每组按未舍入的衰减判定，在对应频带旁标出超过 3 dB 的增噪，JSON 中见 `rise_bands`。无效组只表示疑似增噪。有效目标组窄带不足 3 dB 时另标 `V3单组<3dB`，JSON 中见 `v3_group_failure`。即使 2.999 dB 显示为 +3.00，也能定位未达标的组。

| 行动 | 何时出现 | 如何复核 |
| --- | --- | --- |
| STOP 停测 | 保护触发或 V3/V4 有效组失败时为 FAIL。无效组仍能算出任一频带增噪超过 3 dB，或目标宽带增噪超过 3 dB 时至少为 EVIDENCE_MISSING | 保持静音。按测点、事件和组号核对保护记录、增益、掉块及功率。另获授权并排除原因后才复测 |
| RECHECK 补证 | 无停测项，但布局、组数或独立事件不足 | 核对 P0、PL、PR 的横移，按同一配置补齐缺组，保留无效行 |
| POSSIBLE 可能有效 | 仅合成 V3/V4 对照满足条件且无停测项 | 仍需该板台架证据和单独现场授权，不能据此开声或认定真实降噪 |

例如已有 12 组合格对照，追加 PR 宽带 1、4、1 并误填 +6.02 dB。复算为 −6.02 dB，报告停测并要求复核。该组不计入统计，不能直接认定为有效的 V4 失败。追加急停记录则始终为 FAIL，即使功率触底或解析失败。普通背景变化的无效组保留供复查，不抵消足量合格证据。

横移按[预检布局](implementation.md)的名义值 0、−20、+20 cm 自动核对。偏离时保留功率统计，测点标缺证据并要求核对摆位，现场容差尚未确定。P1 是室内另一常用位置，横移可以为 0，单一坐标不能证明已经换位。获授权复测时保持音箱、控制麦、增益和复测设备方向不变，只移动独立复测设备，逐点重做 20 秒关、20 秒开、20 秒关。先确认该板恢复条件，明显增噪立即停止。

## 3. 匿名台架预检与记录样例（AC3）

`python3 -m host.evaluate bench --board cardputer_adv --issue "#30"`（板型 `cardputer_adv` 或 `atoms3r_v1b_a166`，Issue `#7`、`#16`、`#30`、`#32`）输出：

- 配置：构建目标、固件名、固件提交与校准代号占位、音量档、增益固定，授权状态 planning-only。
- 布局：控制麦与音箱固定，P0、PL −20 cm、PR +20 cm、P1 室内对照，每次只移动复测设备。
- 预检项 C1–C4、L1–L2、K1：配置一致、校准绑定、音量与增益、插线与扬声器关闭、供电干扰、按键与急停。
- 时间线（相对 16 kHz 样本，无绝对时间）：V5 自检、校准、锁定复核、渐入、仿真外源停止 ≤32000 样本归零、急停/硬故障 ≤1600 样本归零、声学尾音、人工复位后重新自检且校准作废；V6 30 min 28800000 样本有人监测与掉块/断开输入演练；V9 资源与时序；V10 按键、断流、复位、错误校准、旧帧残留。
- 缺项与重测判定：任一 FAIL 阻止该板进入现场并整改重测；缺项为 EVIDENCE_MISSING；只有模拟证据时最多为 SIMULATED_PASS。

预检的"实测"列恒为"待实测"，由台架流程另行填写，可用词汇只有 待实测/FAIL/UNVERIFIED，合成演练才允许 SIMULATED_PASS。`--retest 记录.json` 读取预检 JSON 给出重测判定，可一次复检同一目标的多份记录。缺少 SIMULATED 标识或实测列填写 PASS/通过 时拒绝（退出码 1），禁止生成实机通过记录。含设备标识、绝对时间、位置或音频字段的记录同样被拒绝。样例记录使用原表头，备注写明 SIMULATED，可直接送入 `recompute` 验证 +6.02 dB。

### 复制样例时怎样保留形态

从 `bench` 文本复制表头和样例行，或取 JSON 的 `record.rows[0]`。两种方式都沿用原 28 列。先核对板型、固件提交、校准代号和音量档。即使提交相同，ADV 独立版的 `ADV-<校准代号>` 和 Launcher 的 `LNC-<校准代号>` 也要分开复算。Atom 独立版用 `A16-<校准代号>`。#32 沿用对应独立版的占位。

例如，独立版同一事件两组，Launcher 另一事件一组，各自都缺证据。合并送入 `recompute` 应退出 1，提示差异列为校准代号。**保持静音，保留原记录，按形态分开核对**。不能去掉前缀或改成同一代号来凑组。占位只用于合成演练，不能证明两次校准、摆位或声路相同。

旧 ADV 样例单独取出后只有 `<校准代号>`，无法辨别形态。即使组数够，仍需核对来源并分开重做。仍可查看各组功率，保护和增噪仍须优先停测。原有集成版的整份文件或 `precheck` 能从配置核对形态，可以直接复检，无需改写历史记录。整份文件必须与当时的样例配套，不能交换新旧样例。分板报告里的 `config` 展示当前目标模板。复盘旧占位时请按输入序号查看原文件。已经手填独立校准代号的普通表格照原规则分组，程序无法辨别被人为改写的来源。

### 先核对构建用途

**当前六份镜像均禁止上板。** [默认版](build.md)只执行静音内存自检。校准、等待和急停演练对应含调度入口的离线集成版。按同一提交的构建记录核对下表，前缀区分大小写。#32 按两板各存一份，Launcher 禁止自刷。

| 任务与形态 | 构建目标 | 应用文件 | 版本前缀 |
| --- | --- | --- | --- |
| #16、#32 ADV 独立 | `cardputer_adv_integrated` | RoomToneANC-Cardputer-ADV-Integrated.bin | `ADV-` |
| #7、#32 Atom 独立 | `atoms3r_v1b_a166_integrated` | RoomToneANC-AtomS3R-A166-Integrated.bin | `A16-` |
| #30 ADV Launcher | `cardputer_adv_launcher_integrated` | RoomToneANC-Cardputer-ADV-Launcher-Integrated.bin | `LNC-` |

例如在干净检出的根目录生成 #30 的合成预检，再复检并放进分板报告。未补记录时应看到 EVIDENCE_MISSING。

```sh
rev=$(git rev-parse HEAD)
work=$(mktemp -d)
python3 -m host.evaluate bench --board cardputer_adv --issue "#30" --commit "$rev" --json --output "$work/launcher.json"
python3 -m host.evaluate bench --board cardputer_adv --issue "#30" --commit "$rev" --retest "$work/launcher.json"
python3 -m host.evaluate report --commit "$rev" --bench launcher "$work/launcher.json"
```

复检接受完整生成结果或单独的 `precheck` 对象。完整结果中的 `record` 必须与该板该任务的原始合成样例一致。重复键、额外字段和配置错配均拒绝。若把复检输入换成旧版同板自检模板，或在两份 ADV 独立版记录之间混入 Launcher 整包并指定为 adv，命令应退出 1，整批没有可用结论。复检与分板报告均在标准错误给出操作提示。**停测并保持静音**，保留原记录及其失败原因，核对目标、文件、版本和提交。重新生成模板，按正确配置重新演练，不能仅靠改名或抄入旧的通过标记迁移。

模板给出预期配置，不能证明手中镜像内容、调度入口、可用内存或实机行为。V7 仍要另查同提交 required 的构建、入口和内存记录。获得单独台架授权后，先核实获准版本、断电恢复和独立停止路径，再按相应任务从隔离输出开始。

在生成的 JSON 中修改以下合成读数即可演练复检。预检与时间线的 real 保持待实测，只有 simulated 列可填 SIMULATED_PASS。全项模拟通过仍不证明实机通过。输出 failures 与 missing 分别保留失败和缺项，失败优先。

- calibration 按[标定规则](implementation.md)演练单频点三次探测。每次 prominence_db ≥10，amplitude_db 极差 ≤2，phase_deg 按圆周最短包络弧 ≤20°。
- resources 要求覆盖至少 225000 块，内部内存低水位和栈余量均大于零，CPU 负载在 0–100%，队列峰值非负，最大块耗时为正且严格小于 8000 µs（与[调度器](../firmware/runtime/scheduler.h)一致），分配失败、丢块、溢出与截止期违约均为零。短时覆盖单列缺项。
- stops 分别核对撤源 source、急停 emergency 和硬故障 fault。每次演练可用独立的 16 kHz 相对时钟。同一次演练四个点必须来自同一条数字输出记录，使用非负整数样本号。撤源最多 32000 样本，另两项最多 1600 样本。

### 确认停机前有输出

先看触发前的一个块，再看停机用了多久。若设备早已静音，按下急停时看到全零也不能证明控制中能及时停止。

| 字段 | 记录什么 |
| --- | --- |
| `trigger` | 检测到撤源、急停或硬故障的样本 |
| `last_before` | 触发前末个非零输出点，应在 `[trigger − 128, trigger)` 内。允许触发恰逢过零 |
| `last` | 此次停止前最后一个非零输出点，包括触发后的尾部 |
| `zero` | 从触发起首次确认数字静音的样本，可等于 trigger，必须晚于 last |

例如 `trigger=384000, last_before=383999, last=384383, zero=384384` 表示触发前一块有输出，撤源后 384 点（24 ms）确认数字归零。若按键当块立即归零且 `last=383999`，旧记录可直接用 last 证明触发前活动。省略 last_before 和填 null 均表示没有额外观测，只有 last 早于触发时才可沿用。若 last 落在触发当点或之后，必须另有 last_before。不可倒推为 trigger 减一，也不能照抄模板。两次声明的触发前末点互相矛盾时判 FAIL。

`bench --retest` 的 `stop_checks` 和 `report` 对应形态的每条 bench 记录将触发点作为相对零点。

- `last_before_offset` 与 `last_offset` 分别是两个非零点减去 trigger 的结果。负数表示早于触发。
- `delay_samples` 是 zero 减去 trigger，`limit_samples` 是上限。无法计算的间隔显示 null。复检不回显时钟起点。为防止时钟与零占位混填后泄露原数，报告只显示从触发前 128 点到触发后 32000 点的间隔，超出范围的字段显示 null 并列入 `hidden_offsets`。判定始终使用原值和各自的期限。工具不能判断输入采用了什么时钟，禁止填入绝对时间。

缺前序活动证据会让 V5 和 V10 缺证据。时序矛盾或超限优先判 FAIL，其他缺项同时保留。单项时序合格不能覆盖同一次复检的其他失败或实测缺口。

[整链回放](offline.md)的 V5 数值行标明 variant 和 mode。source_loss 对应 source，stop 对应 emergency，gap 对应 fault。逐次使用同一行的四个点，单次与持续撤源分别复检。仅为数值演练。取得独立台架许可后，先隔离输出并验证急停通道。按板和形态分别观察活动、触发、归零与后续是否再输出。没有活动证据时保持静音，检查授权和观测位置后另行重测。出现超限、意外再输出或无法确认停止时立即停止测试、隔离输出并排查。实机尾音和实听停止时间另测。

### 复检同一目标的多份记录

一批记录共用同一板型、Issue 和提交。每份文件各用一个 `--retest`，可以是原始 bench JSON 或其中的 `precheck`。按发生顺序列出，方便用序号复查。单份沿用原格式。多份在 `records` 中按 `source` 序号保留各次失败、缺项、停止时序和门槛结论。

以下命令在临时目录做两次合成急停演练。首次归零用 1601 点，第二次 1600 点。[分板报告](offline.md)使用同一提交和原始记录，可逐项对照 ADV 的 V5、V6、V9、V10。它还要评估其他门槛和实测缺口。仅含复检结论的输出不能替代原始记录。

```sh
rev=$(git rev-parse HEAD)
tmp=$(mktemp -d)
python3 -m host.evaluate bench --board cardputer_adv --issue "#16" --commit "$rev" --json --output "$tmp/template.json"
python3 - "$tmp" <<'PY'
import json, sys
from pathlib import Path
folder = Path(sys.argv[1])
demo = json.loads((folder / "template.json").read_text(encoding="utf-8"))["precheck"]
for row in demo["items"] + demo["timeline"]:
    row["simulated"] = "SIMULATED_PASS"
stop = demo["stops"]["emergency"]
for attempt, delay in enumerate((1601, 1600), 1):
    stop["zero"] = stop["trigger"] + delay
    with (folder / f"adv-{attempt}.json").open("x", encoding="utf-8") as out:
        json.dump(demo, out)
PY
python3 -m host.evaluate bench --board cardputer_adv --issue "#16" --commit "$rev" --retest "$tmp/adv-1.json" --retest "$tmp/adv-2.json"
python3 -m host.evaluate report --commit "$rev" --bench adv "$tmp/adv-1.json" --bench adv "$tmp/adv-2.json"
```

先看批次 `verdict`，再看各次 `failures`、`missing` 和 `stop_checks`。批次与每个门槛各自取最差，交换顺序不影响结论。

- **FAIL 即停测。** 示例中第一次超限 1 点，V5 和 V10 均为 FAIL。第二次恰好达标也不能消除已有故障。保留触发和归零证据，整改后重测，该板不得进入现场。指定 `--output` 时，标准错误仍会显示停测提示及失败序号，写入被拒时同样可见。
- **EVIDENCE_MISSING 要补测。** 例如另一次只运行 224999 块，V6 和 V9 就缺证据。整批已有 FAIL 时仍保留该缺项。全部完整且合格也最多是 SIMULATED_PASS，不能据此上板或宣称实测通过。
- 只要有一份记录身份错配、无法读取、损坏、出现重复键或非标准 JSON 数值、含敏感字段或声称实测通过，整批拒绝。按 `--retest 2` 这样的序号定位，保持静音并核对所有记录。单值栏位不得夹带对象或列表。工具不回显路径，不写部分结果。

分板报告的 `--bench 形态 文件` 也可重复，不能与 `--templates` 混用。adv 接受 #16、#32，atom 接受 #7、#32，launcher 仅接受 #30。示例中 Atom 与 Launcher 的台架项保持缺失。若已有同一提交的联合故障记录，可另加 `--recovery build/integration/recovery.json`。

## 4. 输出与退出码

- 报告正文默认写到 stdout。分板报告遇到停测项或指定输出文件时，还会在 stderr 给出[行动提示](offline.md#生成分板报告)。请分开两个流，以免非 JSON 文本混入正文。`--output` 仅允许在系统临时目录排他新建文件，拒绝空路径、已有文件、docs/ 与任何 measurements.csv。原表保持只有表头。
- `--json` 输出结构化结果。
- 退出码 0 仅表示计算完成，须另看结论。1 表示输入被拒绝。2 表示用法错误或输出路径被拒绝。`bench` 的 `--board`、`--issue`、`--commit` 各只能指定一次。

## 5. 验证与证据缺口

根目录运行 `python3 tests/evaluate/run.py -v`，已接入 required。测试覆盖 1/0.25/1 得 +6.02 dB、dB 输入、零值、非有限值、缺列、重复/未知/敏感列、列数不符、增益变化、频差与基线差等号、时长、掉块、保护触发、中心频率、符号写反、不被升级的无效记录、行不被修改、分组隔离、混用与重复拒绝、V3/V4 边界、失败组保留、预检匿名与禁止实机通过、触发前活动与空载反例、停止时限和分板隔离、同一目标多份 `--retest` 的正反顺序与 `report --bench` 逐项对照、三份混合保留失败与缺项、整批拒绝、身份参数重复、`--output` 下的停测提示与单份形状不变、CLI 退出码、原表内容不变与输出路径拒绝。

以上均为主机合成证据。台架 V5/V6/V9/V10、声学尾音、插线与底噪、现场 V3/V4 以及 #8 的独立复算仍未覆盖，标 EVIDENCE_MISSING。
