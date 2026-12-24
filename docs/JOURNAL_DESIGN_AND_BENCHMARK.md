# BePro-J的在线数据路径与评测

## 构建和复现

在仓库根目录运行。主程序使用C++17、C11、pthread、POSIX文件接口和仓库中的FastCDC、XXHash、LZ4、xdelta3。批量评测使用Bash、awk和系统命令。会议版入口`build/bepro`、`build/bestfit`保持原有用法。

```bash
make algorithms && make check-algorithms
make -j4
make test
make sanitize
make ubsan
build/bepro_journal --help
build/bepro_journal INPUT --scheme bepro-j --verify-restore --exact-lz4-compare \
  --trace-csv build/checked.trace.csv
build/bepro_journal INPUT --refresh-mode amortized --refresh-beta 1.25
build/bepro_journal INPUT --refresh-mode fixed --refresh-margin 0.30
build/bepro_journal INPUT --no-refresh
build/bepro_journal INPUT --scheme argus --argus-bins 12 --bucket-cap 4096
build/bepro_journal INPUT --scheme odess-best --odess-direction min
build/bepro_journal INPUT --scheme ada-bepro --trace-csv build/ada.trace.csv
REPS=3 build/bench_suite INPUT build/thirteen-methods my_stream
REPS=3 MIB=12 ORACLE_STRIDE=10 scripts/run_journal_microbench.sh build/micro-new
REPS=1 VERIFY=1 MIB=12 ORACLE_STRIDE=10 scripts/run_journal_microbench.sh build/micro-restore
```

输出目录应为新目录。每次运行单独启动进程，避免前一方案的峰值RSS影响后一方案。校验脚本检查输入与去重统计一致性、13个主方案的重复次数、编码计数、阶段时间之和、恢复深度、增量和DRR。开启`VERIFY=1`时逐行检查已还原块数。所有方案共用一个二进制和同一数据路径。

## 在线算法

[论文伪代码](journal_v2_algorithms.tex) 由`scripts/journal_algorithms.sh`提取C++对应函数旁的`//%`注释生成。文件头记录来源校验值。修改实现时同步检查对应伪代码，执行`make algorithms`更新，再执行`make check-algorithms`。该检查也进入`make test`。六段伪代码均已通过逐行提取比对、括号和控制结构检查。排版需在配有LaTeX宏包的环境中另行检查。校验值能揭示源文件与生成物的版本偏差，算法语义另由差分和端到端测试验证。

### 分块、准入、编码和恢复

1. `journal_pipeline.h`按顺序读取1 MiB缓冲区。余量不足32 KiB时保留未处理后缀并补读。每次用normalized FastCDC方法3切出一个目标块，完成当前块的全部决策后再切下一块。
2. 以XXHash64和长度筛选，逐字节比较哈希命中项。相同内容复用首次出现的唯一块ID，哈希冲突可以保留多个不同块。唯一ID从0递增。位置目录保存文件偏移、长度、引用ID、深度及刷新和入表状态。辅助读取使用`pread`，要求输入是处理期间内容固定、可随机读的普通文件。
3. 唯一块先提取特征并检索。无候选或未准入时只运行LZ4。准入后先读取基块并运行xdelta3。记目标大小为$a$，Delta载荷为$D$，总成本$d=D+M$，引用开销$M$默认8 B。独立编码成本$L=\min(a,|\mathrm{LZ4}(t)|)$。
4. 原始及LZ4块深度为0，Delta深度等于基块深度加一。仅当$D_{\max}=0$或当前深度小于上限时才可进入候选索引。引用严格指向更小的唯一ID。默认$D_{\max}=1$，每个Delta只依赖一个独立块。0表示无界。重复块复用规范ID。
5. `--verify-restore`对选中的表示调用`LZ4_decompress_safe`、`xdelta3_compress_bounded(...,0)`或直接还原原始字节，逐块比较长度和内容。引用的源字节已经在更早时刻验证。原型以原文件为随机读后端，未写出持久化归档，未计量从归档递归恢复的I/O。

### 自压缩率感知的快速路径

全部方案共用编码器和校准策略。初值$\hat r=1$，每次实际执行LZ4后更新$\hat r\gets\hat r+\alpha_L(L/a-\hat r)$，包括最终选用Delta的配对样本。`--lz4-alpha`默认0.1。当前决策使用更新前的估计$E=\hat r a$。

- Delta失败、$d\ge a$、启用`--exact-lz4-compare`或Gear Best-Fit命中诊断采样时都运行LZ4。
- 其余情况下，只有$D\le\lambda E$才能进入快速路径，`--lz4-fallback-ratio`默认0.5。启用刷新且会到达链深边界时，还要满足$d\le\phi E$。下文定义的$\phi\le\theta$为未施加实证阻尼的门槛。两项检查合起来保证$D\le\min(\lambda,\theta)E$，并把元数据和需要统计的探测机会纳入配对判断。只有实测$L$才能决定主动刷新。
- 每遇到一个合格目标，流级计数器$j$加一。当$j$是`--cal-period`的倍数时强制运行LZ4，默认周期16，周期1表示全部配对。其余合格目标直接存Delta，不用预测值更新收益。精确模式不累计快速命中和校准次数。
- `fast_hits = calibrations + unpaired`。流级校准限制了连续跳过LZ4的次数，稀疏档位仍可能长期没有配对。负载突变时，$\hat r$会滞后于当前块。需要逐块确定成本排序时使用精确模式。

### 单跳链约束下的复用率门控刷新

在$D_{\max}=1$时，即使Delta只比独立压缩少1 B，选择Delta也会使该块失去入表资格。持续小幅编辑的版本流会反复命中早期基块，后续版本只能向旧内容编码。主动刷新为独立块可以为后续版本提供更接近的新基块。

**成本模型。** 设候选块总成本为$d=D+M$，独立存储成本为$L$。考虑接下来$R$次直接复用，把不刷新时每次成本近似为$d$，把改用新锚点时每次成本近似为$fL$。给独立块成本乘以安全系数$\beta\ge1$，比较两种选择的总成本。对$0<d<L$，有

$$
(1+R)d>\beta L+RfL
\quad\Longleftrightarrow\quad
q=\frac{d}{L}>T(R,f)=\min\left(1,\frac{\beta+Rf}{1+R}\right).
$$

$\beta$只用于决策。真正写入的字节按$L$计。`--refresh-beta`默认1.25。$\beta$增大时刷新条件更严格。

**负反馈的范围。** 固定$f$时，$R\le(\beta-1)/(1-f)$对应$T=1$。超过这段平台后，$\partial T/\partial R=(f-\beta)/(1+R)^2<0$。例如$f=0.10$、$\beta=1.25$时，$R=0,6,10$对应的门槛为1、0.2643、0.2045。同一窗口的其他事件不变时，将一个Delta改为成功入表的锚点会减少分子并增加分母，下一次门槛随之升高或不变。实际流的窗口会滚动，刷新还会改变后续检索、准入和配对样本。这一局部负反馈不能推出全局收敛或每个窗口的DRR单调增加。

**在线估计。** `RefreshController`只保留常数个计数器与比率。已有目录`Record`记录是否主动刷新、是否以深度0成功入表，以及成熟前的直接复用数。块长上限32 KiB，使用16位长度，64位目标上的记录共32 B。`--window`默认100，控制器按唯一块推进，重复块不改变状态。

1. 在处理唯一ID为$x$的块之前，使用最近至多$W$个已完成唯一块上的$R_s=N_\Delta/\max(1,N_A)$。分子只计实际存为Delta的块，分母只计成功入表的深度0块，含自然入表和主动刷新。$R_s$是流级代理量，尤其在多跳时会包含对非零深度块的引用。
2. 刷新锚点$i$在处理完$x=i+W$后成熟。年龄$1$至$W$的直接引用累计到$U_i$，包含恰好在$W$处发生的引用。第$H$个锚点成熟时更新$r_m\gets r_m+(U_i-r_m)/\min(H,h)$，$h=8$。前8次为算术均值，随后每次成熟衰减旧证据的$1/8$。对已经成熟的锚点，每次迟到的直接引用在发生时增加$1/\min(H,h)$，不再增加成熟数。若同块另有锚点成熟，先计迟到引用，再结算到期锚点。流结束时未成熟的锚点不计零。`r_realized`是按成熟事件衰减的复用估计，累计直接引用另见`anchor_reuses`。
3. $H<h$时采用$R_e=R_s$，其后采用$R_e=\min(R_s,r_m)$。决策门槛$\theta=T(R_e,f)$，未施加阻尼的门槛$\phi=T(R_s,f)\le\theta$。当原有锚点被大量使用而刷新锚点无人引用时，阻尼会抬高门槛。
4. $f$初值0.15。只有实际存为Delta、实测了$L$、且基块年龄不超过$W$或基块由刷新产生时才采样。强制比较更常覆盖偏大的Delta。为侧重低漂移样本，若$q<f$取权重0.5，否则取0.1，执行$f\gets\operatorname{clip}(f+w(q-f),0.02,0.80)$。这是非对称EWMA，配对策略会影响估计。

**决策与探测。** 仅BePro-J对成功编码后将达到链深上限的块检查刷新。`--refresh-mode amortized`为默认值。配对且$0<d<L$、$q>\phi$时，先用`canAnchor`检查容量。若不能入表，保留Delta并增加`refresh_blocked`。能入表且$q>\theta$时刷新。对$\phi<q\le\theta$的受阻尼机会，每累计32次刷新一次并增加`refresh_probes`。计数跨窗口保留，周期按受抑机会计算。$R_s=0$时$\phi=1$，不会触发正常刷新或探测。探测锚点同样需要成熟后才能提供实证均值。恢复速度还受可用机会及后续复用速度影响。

`--refresh-mode fixed --refresh-margin 0.30`令$\theta=\phi=0.70$。固定模式实际比较$(L-d)/L<m$，先计算字节差以保留等号处的Delta。老命令只给`--refresh-margin`时沿用固定策略。`--no-refresh`等同于`--refresh-mode off`。固定边际为0、无界深度和其他方案也关闭刷新。普通LZ4胜出、平局和Delta失败均不计主动刷新。

**收益口径。** 实际配对时，准入器观测$y=\max(0,L-d)$，使用$y/a$更新对应档位。主动刷新时将目标存为深度0的LZ4或raw，增加`anchor_refreshes`并把$y$计入`refresh_cost_bytes`。预算、冗余判断和`observed_gain_bytes`使用实际兑现量$g$，刷新时$g=0$，其余配对时$g=y$。刷新锚点必须成功入表。未配对时不更新收益EWMA。完整空间效果用两条流实际存储字节之差衡量，局部代价和引用次数不能直接换算成收益。存在未配对块时，套件用独立的`dedup-lz4`结果传入`--baseline-bytes`，只用于报告。

### 稀有优先和精确剪枝

`journal_features.h`以固定种子922生成相同的奇数乘子和偏移。默认Gear滚动值为`(h >> 1) + G[byte]`，保留`(h & 0x2ac6)==0`的样本，每个仿射变换取32位最小值。无样本时返回空向量，IPDPS保留原始全UINT32_MAX哨兵。Rabin版本对每个滑窗求指纹并取仿射最大值，窗口默认32。用`--feature-extractor rabin`可保持BePro-J其余检索策略不变。

`bepro_journal.h`先定位$N$张表，按桶长和表号升序排非空桶。保留前$m=\min(B,\text{非空桶数})$个。剩余预算$L$初值为$B$。下标$i$从0起，每桶分配$a_i=\min(|b_i|,\lfloor L/(m-i)\rfloor)$，随后从$L$扣掉$a_i$。只访问该桶最新的$a_i$个ID。短桶未用完的预算进入后续桶。关闭稀有优先仅保留表号顺序。

剪枝比较的是同一组已分配后缀。处理第$i$个桶前，剩余票数上界$r=m-i$ **包含当前桶**。未见候选在$r=k_{best}$时仍能凭较新ID决胜，所以只在$r<k_{best}$时跳过新候选。已有候选按字典序比较$(k_x+r,x)$和$(k_{best},b)$，始终允许当前领先者继续得票。若候选数乘以$1+\lfloor\log_2 a_i\rfloor$不超过$a_i$，且新候选已无获胜机会，则在有序环形后缀内二分探测。否则按新到旧逐个访问。满$N$票即停，同为满票的块在首桶和末桶都按ID递减访问。实际比较次数为`checks`，分配量减实际比较次数为`pruned`。

候选票数、第一次出现的全局位置和最近一次桶内位置存在复用数组中。相同票数取最大ID。设总分配量为$A\le B$，在均摊哈希成本下每次检索为$O(N\log N+A)$，临时空间为$O(N+A)$。剪枝与同预算无剪枝结果完全一致，预算外候选没有这一保证。

### 分档控制和窗口控制

`journal_control.h`为每个$k$保存归一化收益均值、正收益概率和计数器，共$O(N)$空间。前8个成对样本放行，首样本直接初始化，后续以$\alpha=0.2$更新$\mu_k$和$p_k$，观测量分别为$y/a$和$[y>0]$。当$\mu_k\ge0.02$时放行。阈值是给定的净节省率要求，不从运行时间拟合。低于阈值时每第32次关闭档位命中执行一次探测。收益恢复过线时清零关闭计数。快速模式若探测命中短Delta而缺少LZ4对照，随后临时放行8次，按实际尝试递减。计数周期以该档命中次数为单位，不能换算成固定的输入块数。

预算初值512，默认范围32到8192。窗口保留最近100个唯一块，每50个唯一块重评一次。检索占比为检索时间之和除以检索、Delta、LZ4三者时间之和。深层占比为最终候选第一次出现于预算后半段时的实测节省字节之和，除以所有实测节省字节之和。空分母记0。该指标按首次发现位置归因，未重新检索半预算来计算反事实差值。

- 检索占比超过0.30时，预算取原值的四分之三向下取整，并受下限约束。
- 检索占比低于0.10且深层占比超过0.05时，预算增加原值的四分之一向上取整，并受上限约束。
- 其他情况保持原值。机器调度和计时会改变阈值附近的控制决策。固定预算复现使用`--no-budget-ctrl --budget B`。

### 索引维护与内存

每桶按到达顺序追加，达到默认容量4096后一次覆盖最老的一个ID。若$k\ge\lceil3N/4\rceil$、实际兑现的$g/a\ge0.25$且目标桶的平均填充率至少50%，跳过当前块。单跳模式已经拒绝所有Delta块，冗余控制的独立贡献需通过双跳或无界实验测量。`--no-im`保留深度边界与环形容量。

`--memory-budget-mb`按预计不同桶数、表对象、节点及哈希槽预留量推导有效容量。预算不足时逐次减半并保留各桶最新的条目。连每桶一个ID都无法容纳时整块拒绝插入。具体公式见伪代码的Insert。预算作用于常驻相似索引的估算值。逻辑字节数统计键与有效ID。结构估算包含表对象、实际哈希槽、节点值、每节点两个指针和桶向量已分配容量。外部索引还计入表级搜索限额数组。临时特征和候选计票缓冲计入进程RSS。RSS来自`getrusage`，覆盖整个进程。去重哈希表、位置目录和精确延迟样本随唯一块数线性增长，独立于相似索引预算。

## 外部基线与旧版原型审计修复清单

对照原始源码中的取值方向、分组、检索和插入规则，将实现拆到[特征提取](../bePro/journal_features.h)、[相似索引](../bePro/baselines.h)和[Ada控制](../bePro/journal_ada.h)。下表行号指只读参考版本。所有方案共用分块、去重、编码、恢复深度、逐阶段计时和校验。主动锚点刷新仅用于BePro-J。

| 方案及参考位置 | 复现的选择规则 | 修复及对照 |
|---|---|---|
| `finesse-first`、`finesse-best`，`finesse/finesse.h:92–161` | 用$\lfloor ni/N\rfloor$划分12段，各取Rabin原始最大值。每3个排序，从4组相同列取值组成3个SF | 子段内Rabin窗口取$\min(W,\mathrm{len})$。有空段时跳过该块的检索和入表。校验维度，去掉变长栈数组、无用仿射表和随机起始表 |
| `ntrans-first`、`ntrans-best`，`ntransform/transform.h:102–124,166–172,253–272` | 全块Rabin滑窗，每个仿射变换取最大值。相邻4项组成一个SF，共3个 | 短块按实际长度计算。Best在各桶并集上计票，交集为空时仍能选出最高票，全部未命中则返回无候选 |
| `odess-first`、`odess-best`，`odess/odess.h:114–162,181–190` | 原版第146行取仿射**最大值**，按`feature[j*3+i]`跨组组成3个SF | 恢复MAX与跨组布局。无采样点时不查询、不插入。`--odess-direction min`与BePro-J共享原始特征，仍用跨组SF。此前期刊版使用MIN和连续分组，旧Odess结果不可混用 |
| `palantir-first`、`palantir-best`，`palantir/palantir.h:126–189,210–238`及`palantir_split.cpp:143` | 12个Gear仿射最小值。各层分别为3×4、4×3、6×2（表数×每表特征数），按`feature[j*表数+i]`拼接。优先查第一、二、三层，在首个命中层内决胜 | 拒绝非12特征。无样本时跳过。在13张哈希表上用find查找。命中第一层即跳过插入，即使最终选择LZ4或使用无界链也保留此规则 |
| `argus`，`argus/argus.h:166–259`及`argus_split.cpp:22–38` | 每个有采样的bin独立取仿射最大值。在全部命中桶保留的ID上完整投票 | `find`未命中不建桶。有效位区分空bin与真实零键。仿射数组按bin数分配，高16位取模。环形限容，最新ID决胜，复用计票缓冲 |
| `ada-bepro`，`ada_bepro/ada_bepro.cpp:70–72,142–167`及`ada_bepro.h:192–206,309–329` | Gear取MIN，保留收益阈值、插入阈值、全局收益和表级锯齿限额 | 无有效引用时不读基块。未编码时不产生收益观测。真实载荷用`std::optional`传递。统一ID、计时和深度检查取代旧版未声明ID、未初始化耗时和INF占位 |
| `ipdps-bepro`，`bePro/bepro_index.h` | 默认5特征，$k\ge2$准入，$k\le4$可插入，保留表级锯齿和无样本时的全UINT32_MAX向量 | 统一为单遍、有界链和最新ID决胜。300个版本与会议版核对特征、搜索与淘汰。TC另测12特征和无界深度 |
| 共用xdelta3解码器，`util/xdelta3/xdelta3-decode.h` | COPY指令可完全从基块生成目标，数据段长度允许为0 | 空段使用有效的同址起止指针，消除空指针加零。ADD先比较剩余长度再移动游标。独立COPY往返用例覆盖原先的UBSan报错 |

### 特征、投票与插入

Rabin基数为37，模数为1,000,000,007，`--rabin-window`默认32。Gear采用与BePro-J相同的采样掩码和256项常量。Finesse、N-Trans和Odess默认`--sf-count 3 --sf-width 4`，显式给定的总特征数须等于二者之积。生成SF时把组内各项扩为64位无符号数后以种子0做XXH64。提取和组键只计算一次，计入`feature_us`，检索和插入复用这些键。

First按表号递增查找，返回首个命中键的最新ID，每键仅保留一个ID。Best比较匹配SF数，票数相同时选择最大ID。按新到旧扫描，只有满票时可以提前返回。Palantir不跨层累加。投票使用可清空复用的开放寻址数组。索引使用`std::unordered_map`，结果与哈希表遍历顺序无关。所有方案在入表前都检查实际存储深度，`--max-chain-depth 0`仅解除链深限制。不同方案的选中结果会改变后续可用基块集合。

**Argus分桶。** 原入口要求显式传入`SF_NUM`，没有内置默认值。本套件取`--argus-bins 12`与12特征配置对齐，允许1至1024，独立于`--features`，TC另测6。令`bin = (hash >> 16) % bins`，高位与采样掩码不重叠。对12个bin，旧4位前缀每个bin只对应1或2个取值，16位时对应5461或5462个取值。实际分布取决于数据。每桶保留最新`--bucket-cap`个ID，默认4096。达到上限后逐项覆盖，仍扫描所有保留项。`baseline_buckets`、`baseline_longest`、`checks`和`evicted`分别给出外部索引的键桶总数、历史最大保留桶长、候选检查次数和替换或裁去的ID数。桶数随输入增长，容量上限只约束单桶。

### 旧版Ada控制器

按旧命令示例取$N=5$、收益阈值$B_a=2$、插入阈值$I_a=4$、全局收益$G=0$和`--monitor 1024`。用反馈前的$I_a$检查$k\le I_a$，待编码确定深度后再入表。没有Gear样本时跳过查询和入表。无候选或$k=0$时不更新阈值。

1. 对$0<k<B_a$，只执行$B_a\gets\max(1,(B_a+k)/2)$。原程序会算出`1-INF/n`并传入更新函数，原函数在此分支上只读$k$。现在从调用处区分拒绝、编码失败和有效载荷。
2. 引用有效且$k\ge B_a$时尝试Delta。编码失败无观测。成功时取$g=1-D/n$，与更新前的$G$比较。若$g>G$，令$B_a\gets\max(1,(3B_a-k)/2)$，且仅在$k<I_a$时更新$I_a$。否则令$B_a\gets\max(1,(B_a+k)/2)$，且仅在$k>I_a$时更新$I_a$。两处插入阈值更新均为$I_a\gets\min(N-1,(I_a+k)/2)$。
3. 仅选中Delta才将本块加入$G=\sum(n-D)/\sum n$。历史反馈沿用载荷$D$，各方案的存储比较均包含引用元数据。`ada_benefit`、`ada_insertion`、`ada_global`和`ada_observations`输出窗末两阈值、全局收益和累计有效观测数，见[A](measurements/A-ada-bepro.trace.csv)、[B](measurements/B-ada-bepro.trace.csv)、[C](measurements/C-ada-bepro.trace.csv)、[D](measurements/D-ada-bepro.trace.csv)。

Ada与IPDPS的表级搜索限额均从1开始。设旧限额为$u$。Ada只在桶长超过$u$时检查最新$u$项并递增限额。当$u$超过monitor时保留最新$u$项，下次限额取$\lfloor(u+1)/2\rfloor$。IPDPS在桶长等于$u$时也递增，超限时把限额和当前桶都缩到$\max(1,\lfloor u/2\rfloor)$。

### 主方案与诊断口径

`dedup-lz4`对唯一块只运行LZ4并与原始长度取小。`bepro-j`默认使用12个Gear最小特征，按单个特征投票，启用分档准入、预算控制、复用率门控刷新和选择性插入。两者与以上11个基线构成13个主方案。

`gear-bestfit`单独用于诊断。对至少命中一个Gear特征且深度合格的全部候选，按票数和ID降序排列。从唯一ID 0开始每隔S块实测全部候选的编码成本，其余块使用第一名。以有正收益的样本为分母，Top-K内任一候选达到最小成本即命中。Regret是第一名回退到独立压缩后的成本与被枚举最优成本之差，百分比以枚举最优净收益为分母。候选范围受该诊断流的历史和特征交集约束。

非采样块按桶长升序组织候选列表，按ID降序计票。当前最高票为k且剩余R个非空桶时，只有命中前R−k个桶之一的ID才有机会超过k票。其余ID至多打平，且比已选ID小。R≤k时结束搜索。`--no-prune`可切换到全桶扫描。

采样块默认单线程评估全部候选。`--threads N`（套件变量`ORACLE_THREADS`）包含主线程，候选数达到4时并行评估，成本相同选ID最大的候选。并行批次的墙钟时间计入`delta_us`，其中包含并发读取参考块的时间。`--oracle-max-candidates M`（`ORACLE_MAX_CANDIDATES`）默认为0。正值只评估排名前M的候选，收益、Regret和Recall均以该子集为准。此时结果为近似值，复现实验时从`commands.sh`核对参数。

- DRR为总输入字节除以存储字节。重复引用及所有方案共有的目录开销不计入分母，Delta额外计入默认8 B。净增量为`100 × (dedup_lz4_bytes − stored_bytes) / dedup_lz4_bytes`。
- 每次真正执行的特征提取、检索、插入、去重、读基块、Delta、LZ4都单独累计纳秒，包括落选和失败尝试。另列`chunk_io`、`verify`和`other`。后者为完整处理时长减去上述互斥阶段，包含控制、统计、目录和轨迹输出。总时长从第一次读输入到轨迹关闭。延迟分位数选择和汇总打印在计时后完成。
- `search_MiB_s`仅计检索。`retrieval_MiB_s`为唯一字节除以特征、检索和插入总时间。端到端吞吐按总输入字节计算。P50/P95/P99对每个唯一块的检索用时取最近秩。无检索的对照在表中标为横线。FSO在本实现中定义为未被选作最终表示的Delta尝试占全部尝试的百分比，其中包含主动刷新的Delta尝试，另列`feature_space_pct`和`search_share_pct`。
- 轨迹按每W个唯一块输出非重叠统计和尾窗，`total_bytes`是累计位置，`next_budget`为下一块的预算。仅有重复块的尾窗DRR记NA。`lz4_ratio`和各档均值、命中、探测与有效样本数是窗口末状态。快速命中、校准、配对尝试、刷新代价和复用按窗口计数。控制器内部使用重叠窗口。

`theta_adapt`是当前策略对下一块使用的比值门槛，固定模式为$1-m$，关闭时为1。`r_stream`、`r_realized`、`r_eff`、`r_fresh`与`mature_refreshes`是窗末状态。`window_delta`、`depth0_inserts`、`refresh_probes`和`anchor_reuses`记录本窗的实际Delta数、成功入表的深度0块数、刷新探测数和刷新锚点直接被引用的次数。尾窗少于$W$块时，`r_stream`仍取最近至多$W$个唯一块。`refresh_probes`与分档准入的`probes`独立。

## 四类合成流实测

本地环境为macOS ARM64、Apple Clang 17、`-O2`。每条流12 MiB，共48 MiB。三个重复按指标取中位数，Gear Best-Fit只在首轮执行，采样步长10。每条流包含13个主方案、19种消融与1种采样诊断，计时记录共$4\times(32\times3+1)=388$条。另以`VERIFY=1 REPS=1`独立运行132次，累计检查158,697个块，其中48,451个Delta，全部还原一致。独立还原轮与计时首轮逐配置核对存储字节、块数、Delta数和最大深度。四条流与上轮和独立还原轮逐字节相同。共用配置与上轮逐次比对，只有Odess两种方案的存储字节改变。生成和校验输入后运行，吞吐反映短流热缓存环境。

[逐次计时](measurements/summary.csv) · [中位数与范围](measurements/medians.csv) · [配对对照](measurements/comparison.csv) · [独立还原](measurements/verified.csv) · [配置与校验值](measurements/manifest.txt) · [逐块复算](measurements/selected-audit.csv) · [上轮固定策略](measurements/fixed-0.30/summary.csv) · [校准前版本](measurements/before-refresh/summary.csv)

| 流 | 生成方法 | 总块 / 唯一块 |
|---|---|---|
| A | 6 KiB页面共享HTML和JS片段，固定站点标识经筛选以制造Gear热点，后续抓取局部改写128 B | 1254 / 1253 |
| B | 四组64 KiB数据行复用短头部，随后一组64 KiB独立二进制噪声 | 1259 / 1259 |
| C | 32个源文件按版本遍历，保留未变文件并更新常量或替换整文件 | 1125 / 841 |
| D | 每段3 MiB，依次为代码、低相似、网页和延续先前版本的代码 | 1171 / 1026 |

### 复用率门控与两个消融

IPDPS指统一单遍框架下的`ipdps-bepro`，其余行均为BePro-J。`off`关闭刷新，`fixed`固定边际为0.30，`amortized`使用默认安全系数1.25。四种方法均限制为单跳。净增量相对Dedup+LZ4，端到端单位为MiB/s，P99为检索微秒数。刷新和复用分别指主动刷新次数和这些锚点随后被选作Delta基块的次数。净省字节为同一条流、同一重复中`no-refresh`的存储量减去当前方案的存储量，再对三个差值取中位数。IPDPS与BePro-J还存在特征和检索差异，IPDPS行只作全系统对照。

| 流 | 方案 | DRR | 净增量(%) | 端到端 | P99 | 刷新 | 复用 | 当次放弃(B) | 净省(B) | 最大深度 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | IPDPS | 1.1314 | 11.242 | 487.7 | 5.583 | 0 | 0 | 0 | 77072 | 1 |
| A | off | 1.1236 | 10.627 | 413.3 | 2.208 | 0 | 0 | 0 | 0 | 1 |
| A | fixed | 1.1341 | 11.456 | 401.9 | 2.208 | 49 | 13 | 5437 | 103839 | 1 |
| A | amortized | 1.1292 | 11.071 | 396.3 | 2.333 | 5 | 9 | 694 | 55592 | 1 |
| B | IPDPS | 1.0020 | 0.040 | 678.7 | 0.500 | 0 | 0 | 0 | -5482 | 1 |
| B | off | 1.0025 | 0.084 | 512.6 | 1.042 | 0 | 0 | 0 | 0 | 1 |
| B | fixed | 1.0016 | 0.000 | 458.5 | 1.250 | 69 | 0 | 14986 | -10523 | 0 |
| B | amortized | 1.0025 | 0.084 | 506.2 | 1.250 | 0 | 0 | 0 | 0 | 1 |
| C | IPDPS | 11.0357 | 71.525 | 174.2 | 0.375 | 0 | 0 | 0 | 399759 | 1 |
| C | off | 8.1710 | 61.542 | 121.3 | 0.917 | 0 | 0 | 0 | 0 | 1 |
| C | fixed | 9.9763 | 68.501 | 140.0 | 0.958 | 27 | 270 | 9895 | 278672 | 1 |
| C | amortized | 12.5183 | 74.897 | 196.2 | 0.959 | 69 | 328 | 171183 | 534794 | 1 |
| D | IPDPS | 1.9327 | 21.118 | 296.1 | 1.750 | 0 | 0 | 0 | 181694 | 1 |
| D | off | 1.8803 | 18.916 | 210.3 | 1.583 | 0 | 0 | 0 | 0 | 1 |
| D | fixed | 1.9339 | 21.166 | 240.8 | 1.292 | 39 | 127 | 9915 | 185670 | 1 |
| D | amortized | 1.9279 | 20.921 | 272.3 | 1.500 | 28 | 82 | 60557 | 165453 | 1 |

### C的漂移与D的负载切换

**C在第3至第8窗持续刷新。** 默认策略最初两窗的DRR低于固定策略。第3至第8窗每窗刷新5至12个锚点，DRR在14.19至21.71之间。最后一窗只有41个唯一块，DRR降至9.89。全程放弃171,183 B即时节省，存储量从关闭刷新时的1,539,956 B降至1,005,162 B，比固定策略少256,122 B。DRR比固定策略高25.48%，比IPDPS高13.43%，低于N-Trans的12.7207。单跳索引估算从固定策略的0.0713 MiB升至0.0899 MiB。无界模式DRR为22.3292，最大深度22。

[默认轨迹](measurements/C-default.trace.csv) · [固定刷新](measurements/C-fixed-refresh.trace.csv) · [关闭刷新](measurements/C-no-refresh.trace.csv) · [精确配对](measurements/C-exact.trace.csv)。各列取第一轮，$R_e$、$f$和$\theta$是窗末状态。

| 窗 | 唯一块 | 固定DRR | 默认DRR | 固定刷新数 | 默认刷新数 | 默认复用数 | $R_e$ | $f$ | $\theta$ |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 100 | 5.78 | 4.85 | 18 | 3 | 0 | 1.27 | 0.214 | 0.670 |
| 2 | 100 | 15.36 | 11.66 | 3 | 12 | 12 | 4.00 | 0.073 | 0.309 |
| 3 | 100 | 14.48 | 18.79 | 0 | 6 | 32 | 2.91 | 0.070 | 0.372 |
| 4 | 100 | 12.89 | 21.71 | 2 | 6 | 43 | 5.23 | 0.045 | 0.238 |
| 5 | 100 | 9.97 | 15.54 | 1 | 8 | 53 | 6.69 | 0.049 | 0.206 |
| 6 | 100 | 9.07 | 14.19 | 1 | 12 | 57 | 6.14 | 0.077 | 0.241 |
| 7 | 100 | 9.85 | 16.92 | 0 | 9 | 53 | 4.22 | 0.055 | 0.284 |
| 8 | 100 | 8.89 | 17.80 | 0 | 5 | 57 | 7.01 | 0.053 | 0.203 |
| 9 | 41 | 8.48 | 9.89 | 2 | 8 | 21 | 6.14 | 0.044 | 0.213 |

**D恢复刷新有滞后。** [D的默认轨迹](measurements/D-default.trace.csv)第4至第8窗没有主动刷新，窗末门槛均为1。第9窗对旧刷新锚点的24次引用把实证估计从0.582推高到3.582，门槛回落至0.591。第10和11窗分别恢复7次、4次刷新。默认模式全程比[固定策略](measurements/D-fixed-refresh.trace.csv)多存20,217 B，端到端吞吐从240.8升到272.3 MiB/s。四条合成流的默认运行均未触发周期刷新探测。D的恢复由正常复用反馈触发，受阻后的探测重启由下文的专门测试覆盖。

**B消除了低复用刷新损失。** [固定策略](measurements/B-fixed-refresh.trace.csv)刷新69次、后续引用0次，最终没有Delta块。默认策略和关闭刷新都存了52个Delta块，合计比固定策略少10,523 B。[B的默认轨迹](measurements/B-default.trace.csv)全部13个窗末门槛为1。相对Dedup+LZ4的增量只有0.084%。

**A存在长间隔复用。** [A的默认轨迹](measurements/A-default.trace.csv)第1窗刷新5次，第12窗才得到9次后续引用中的7次。全程比关闭刷新少存55,592 B，比固定刷新多存48,247 B。最大深度同为1时，默认的检索P99为2.333 μs，IPDPS为5.583 μs。流级复用率难以预测长间隔后才开始的下一轮抓取。

### 13个主方案

各列为三次运行的中位数。检索全程含特征提取、查找和插入，吞吐单位为MiB/s。P99为检索延迟，单位为μs。索引为末态结构估算，RSS为进程峰值，均以MiB计。深度为最大值和唯一块均值。

| 流 | 方案 | DRR | 净增量(%) | 检索全程 | 端到端 | P99 | 索引 | 峰值RSS | 深度 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | dedup-lz4 | 1.0042 | 0.000 | — | 1804.9 | — | 0.000 | 3.25 | 0 / 0.000 |
| A | finesse-first | 1.1020 | 8.876 | 268.6 | 216.1 | 0.209 | 0.141 | 7.81 | 1 / 0.094 |
| A | finesse-best | 1.1020 | 8.876 | 267.9 | 215.1 | 0.458 | 0.244 | 8.03 | 1 / 0.094 |
| A | ntrans-first | 1.1250 | 10.736 | 262.8 | 205.8 | 0.333 | 0.138 | 7.86 | 1 / 0.113 |
| A | ntrans-best | 1.1250 | 10.736 | 262.1 | 208.9 | 0.375 | 0.240 | 8.03 | 1 / 0.113 |
| A | odess-first | 1.1248 | 10.728 | 1595.2 | 628.1 | 0.166 | 0.139 | 7.84 | 1 / 0.112 |
| A | odess-best | 1.1248 | 10.728 | 1582.6 | 622.0 | 0.250 | 0.240 | 8.03 | 1 / 0.112 |
| A | palantir-first | 1.1337 | 11.429 | 1499.2 | 577.3 | 0.333 | 0.595 | 8.50 | 1 / 0.123 |
| A | palantir-best | 1.1337 | 11.429 | 1434.8 | 561.9 | 0.458 | 1.031 | 9.19 | 1 / 0.123 |
| A | argus | 1.0369 | 3.155 | 1530.8 | 68.9 | 0.625 | 0.210 | 8.03 | 1 / 0.811 |
| A | ipdps-bepro | 1.1314 | 11.242 | 1097.1 | 487.7 | 5.583 | 0.332 | 8.27 | 1 / 0.124 |
| A | ada-bepro | 1.0571 | 5.006 | 1534.4 | 64.9 | 0.584 | 0.018 | 7.69 | 1 / 0.955 |
| A | bepro-j | 1.1292 | 11.071 | 1244.0 | 396.3 | 2.333 | 0.862 | 9.22 | 1 / 0.153 |
| B | dedup-lz4 | 1.0016 | 0.000 | — | 1899.6 | — | 0.000 | 3.25 | 0 / 0.000 |
| B | finesse-first | 1.0016 | 0.000 | 267.4 | 233.1 | 0.209 | 0.152 | 3.52 | 0 / 0.000 |
| B | finesse-best | 1.0016 | 0.000 | 265.9 | 231.9 | 0.417 | 0.267 | 3.69 | 0 / 0.000 |
| B | ntrans-first | 1.0016 | 0.000 | 262.8 | 229.3 | 0.250 | 0.152 | 3.52 | 0 / 0.000 |
| B | ntrans-best | 1.0016 | 0.000 | 261.9 | 228.9 | 0.417 | 0.267 | 3.69 | 0 / 0.000 |
| B | odess-first | 1.0016 | 0.000 | 1595.9 | 857.5 | 0.125 | 0.152 | 3.50 | 0 / 0.000 |
| B | odess-best | 1.0016 | 0.000 | 1588.4 | 860.9 | 0.167 | 0.267 | 3.70 | 0 / 0.000 |
| B | palantir-first | 1.0020 | 0.038 | 1483.3 | 653.9 | 0.375 | 0.650 | 8.47 | 1 / 0.016 |
| B | palantir-best | 1.0020 | 0.038 | 1427.6 | 648.3 | 0.500 | 1.142 | 9.23 | 1 / 0.016 |
| B | argus | 1.0089 | 0.716 | 1496.7 | 122.8 | 0.625 | 0.606 | 8.55 | 1 / 0.420 |
| B | ipdps-bepro | 1.0020 | 0.040 | 1547.7 | 678.7 | 0.500 | 0.421 | 8.30 | 1 / 0.014 |
| B | ada-bepro | 1.0057 | 0.402 | 1547.0 | 209.6 | 0.459 | 0.359 | 8.22 | 1 / 0.209 |
| B | bepro-j | 1.0025 | 0.084 | 1412.4 | 506.2 | 1.250 | 0.984 | 9.17 | 1 / 0.041 |
| C | dedup-lz4 | 3.1424 | 0.000 | — | 801.1 | — | 0.000 | 3.17 | 0 / 0.000 |
| C | finesse-first | 10.3815 | 69.731 | 267.3 | 170.3 | 0.125 | 0.030 | 7.67 | 1 / 0.727 |
| C | finesse-best | 10.3815 | 69.731 | 267.0 | 172.8 | 0.208 | 0.051 | 7.69 | 1 / 0.727 |
| C | ntrans-first | 12.7207 | 75.297 | 263.6 | 157.8 | 0.125 | 0.019 | 7.61 | 1 / 0.809 |
| C | ntrans-best | 12.7207 | 75.297 | 262.1 | 158.3 | 0.209 | 0.034 | 7.67 | 1 / 0.809 |
| C | odess-first | 11.9939 | 73.800 | 1619.4 | 246.2 | 0.167 | 0.019 | 7.67 | 1 / 0.807 |
| C | odess-best | 12.0471 | 73.916 | 1615.4 | 252.7 | 0.250 | 0.034 | 7.70 | 1 / 0.807 |
| C | palantir-first | 8.1221 | 61.311 | 1588.3 | 125.3 | 0.417 | 0.049 | 7.78 | 1 / 0.885 |
| C | palantir-best | 8.1507 | 61.446 | 1565.9 | 125.5 | 0.542 | 0.087 | 7.88 | 1 / 0.885 |
| C | argus | 5.3289 | 41.031 | 1588.2 | 74.5 | 0.542 | 0.037 | 7.77 | 1 / 0.948 |
| C | ipdps-bepro | 11.0357 | 71.525 | 1598.7 | 174.2 | 0.375 | 0.031 | 7.69 | 1 / 0.880 |
| C | ada-bepro | 11.2239 | 72.003 | 1584.6 | 185.7 | 0.375 | 0.035 | 7.66 | 1 / 0.861 |
| C | bepro-j | 12.5183 | 74.897 | 1517.0 | 196.2 | 0.959 | 0.090 | 7.86 | 1 / 0.828 |
| D | dedup-lz4 | 1.5246 | 0.000 | — | 1116.4 | — | 0.000 | 3.22 | 0 / 0.000 |
| D | finesse-first | 1.8922 | 19.429 | 260.9 | 193.3 | 0.292 | 0.084 | 7.73 | 1 / 0.299 |
| D | finesse-best | 1.8922 | 19.429 | 260.1 | 195.8 | 0.292 | 0.150 | 7.86 | 1 / 0.299 |
| D | ntrans-first | 1.9452 | 21.623 | 259.5 | 189.6 | 0.208 | 0.080 | 7.75 | 1 / 0.340 |
| D | ntrans-best | 1.9452 | 21.623 | 256.1 | 186.6 | 0.292 | 0.142 | 7.88 | 1 / 0.340 |
| D | odess-first | 1.9305 | 21.025 | 1607.9 | 403.2 | 0.125 | 0.081 | 7.73 | 1 / 0.334 |
| D | odess-best | 1.9305 | 21.025 | 1572.7 | 386.3 | 0.333 | 0.143 | 7.88 | 1 / 0.334 |
| D | palantir-first | 1.8738 | 18.636 | 1473.5 | 212.1 | 0.458 | 0.335 | 8.20 | 1 / 0.373 |
| D | palantir-best | 1.8754 | 18.707 | 1415.8 | 210.7 | 0.750 | 0.590 | 8.62 | 1 / 0.373 |
| D | argus | 1.7296 | 11.852 | 1533.1 | 85.9 | 0.792 | 0.242 | 8.12 | 1 / 0.725 |
| D | ipdps-bepro | 1.9327 | 21.118 | 1517.5 | 296.1 | 1.750 | 0.206 | 8.03 | 1 / 0.366 |
| D | ada-bepro | 1.9308 | 21.040 | 1533.5 | 150.1 | 0.875 | 0.140 | 7.94 | 1 / 0.591 |
| D | bepro-j | 1.9279 | 20.921 | 1438.5 | 272.3 | 1.500 | 0.512 | 8.67 | 1 / 0.365 |

**A的热点与编码代价。** Palantir两种策略均达到最高DRR 1.1337，First占用0.595 MiB索引，Best占用1.031 MiB。Argus和Ada分别尝试1,016次和1,196次Delta，xdelta3编码占总时间的中位数为90.8%和91.5%。BePro-J尝试197次，检索P99低于IPDPS，端到端吞吐低于IPDPS和Palantir。

**B的边际收益。** Argus存储12,472,273 B，比Dedup+LZ4少89,972 B，净增量0.716%，吞吐122.8 MiB/s。BePro-J少存10,523 B，吞吐506.2 MiB/s。纯去重加LZ4达到1,899.6 MiB/s。四条流中Argus最大保留桶长依次为1、2、1、1，未触及4096上限。容量覆盖由构造的热点测试验证。

**C和D的取舍。** 两条流的最高主方案DRR都来自N-Trans。C上，BePro-J比N-Trans多存15,995 B，端到端吞吐为196.2 MiB/s，N-Trans Best为158.3 MiB/s。Odess Best的DRR为12.0471，吞吐252.7 MiB/s。D上，BePro-J的DRR和端到端吞吐均低于IPDPS。四条流中BePro-J均未取得最高主方案DRR。

### 消融与诊断

每格为DRR和端到端MiB/s。`no-prune`与`no-budget`均固定预算512。`im-paired`与`im-off-paired`统一使用精确比较、双跳和容量2。所有实参见[评测脚本](../scripts/bench_suite.sh)。

| 变体 | A | B | C | D |
| --- | ---: | ---: | ---: | ---: |
| fixed-refresh | 1.1341 / 401.9 | 1.0016 / 458.5 | 9.9763 / 140.0 | 1.9339 / 240.8 |
| no-refresh | 1.1236 / 413.3 | 1.0025 / 512.6 | 8.1710 / 121.3 | 1.8803 / 210.3 |
| exact | 1.1292 / 400.6 | 1.0025 / 509.1 | 12.9148 / 174.7 | 1.9357 / 252.6 |
| exact-fixed | 1.1341 / 393.7 | 1.0016 / 457.1 | 9.9763 / 128.7 | 1.9339 / 220.8 |
| exact-no-refresh | 1.1236 / 406.3 | 1.0025 / 507.3 | 8.1710 / 113.4 | 1.8803 / 197.6 |
| fallback-25 | 1.1292 / 401.0 | 1.0025 / 504.0 | 12.5128 / 195.7 | 1.9276 / 264.7 |
| ipdps-12 | 1.1346 / 435.5 | 1.0040 / 333.1 | 6.8450 / 97.0 | 1.8538 / 176.0 |
| no-gf | 1.0638 / 57.7 | 1.0105 / 105.6 | 11.9653 / 152.7 | 1.8415 / 95.7 |
| no-rare | 1.1292 / 394.7 | 1.0025 / 509.1 | 12.5183 / 194.0 | 1.9279 / 270.2 |
| no-budget | 1.1292 / 400.4 | 1.0025 / 497.9 | 12.5183 / 196.0 | 1.9279 / 271.9 |
| no-prune | 1.1292 / 393.1 | 1.0025 / 504.8 | 12.5183 / 192.6 | 1.9279 / 265.5 |
| no-im | 1.1292 / 401.2 | 1.0025 / 508.0 | 12.5183 / 197.4 | 1.9279 / 268.8 |
| depth-0 | 1.1346 / 397.5 | 1.0028 / 457.1 | 22.3292 / 228.6 | 2.0014 / 294.4 |
| depth-2 | 1.1346 / 397.4 | 1.0026 / 485.2 | 13.2640 / 179.7 | 1.9658 / 275.3 |
| depth-4 | 1.1346 / 399.3 | 1.0026 / 502.0 | 14.9177 / 180.3 | 1.9847 / 283.9 |
| im-paired | 1.1348 / 425.3 | 1.0022 / 555.9 | 15.1319 / 181.5 | 1.9700 / 261.4 |
| im-off-paired | 1.1348 / 427.3 | 1.0022 / 558.4 | 14.2167 / 173.1 | 1.9682 / 264.1 |
| budget-64 | 1.1294 / 426.9 | 1.0027 / 481.6 | 12.5669 / 193.9 | 1.9279 / 267.5 |
| rabin | 1.1273 / 196.0 | 1.0043 / 160.0 | 13.4885 / 138.3 | 1.9526 / 155.7 |

| 流 | Gear Best-Fit样本 | 正收益样本 | Top-5 Recall(%) | 首选Regret(B) | 首选Regret(%) |
| --- | ---: | ---: | ---: | ---: | ---: |
| A | 126 | 125 | 100 | 0 | 0.000 |
| B | 126 | 63 | 100 | 742 | 6.395 |
| C | 85 | 80 | 100 | 10579 | 6.192 |
| D | 103 | 82 | 100 | 2527 | 2.808 |

**配对采样会改变后续决策。** 对三种刷新策略的快速、精确路径冻结目录后逐块补测，24次[复算](measurements/selected-audit.csv)全部复现流水线存储量，选中的Delta没有一个比同块独立压缩更大。精确模式与默认模式在A、B上存储量相同，在C、D上分别少存30,863 B、26,278 B。精确模式增加配对，会改变新鲜成本估计、准入和后续索引内容。C默认有667次快速命中，41次强制校准，共139次配对尝试。全配对的DRR为12.9148，吞吐为174.7 MiB/s，默认吞吐为196.2 MiB/s。

[校准前目录复算](measurements/fixed-0.30/selected-audit.csv)显示，最初C的798个Delta全都没有在线配对，逐块补测后均优于独立压缩，387个相对节省不足30%。LZ4对唯一字节的压缩率是42.15%，对含重复块总输入的比例是31.82%。另一个42块受控用例确实存在Delta含引用3,214 B、LZ4仅3,082 B的情况，压缩率预热后选择了LZ4。

默认预算在四条流中均维持512。[收缩测试](measurements/A-tight.csv)将高低阈值设为0.03和0.01，预算从512降至32。B从预算8开始时，[默认](measurements/B-small.csv)和[关闭刷新](measurements/B-small-off.csv)均扩至28。

```bash
make build/audit_selected
build/audit_selected default build/micro-new/inputs/*.bin
build/audit_selected fixed build/micro-new/inputs/*.bin
build/audit_selected off build/micro-new/inputs/*.bin
build/audit_selected exact build/micro-new/inputs/*.bin
build/audit_selected exact-fixed build/micro-new/inputs/*.bin
build/audit_selected exact-off build/micro-new/inputs/*.bin
build/bepro_journal build/micro-new/inputs/A.bin --exact-lz4-compare \
  --rho-low 0.01 --rho-high 0.03 --trace-csv build/A-tight.csv
build/bepro_journal build/micro-new/inputs/B.bin --exact-lz4-compare \
  --budget 8 --budget-min 2 --budget-max 128 --eta-expand 0.01 --trace-csv build/B-small.csv
build/bepro_journal build/micro-new/inputs/B.bin --exact-lz4-compare --no-refresh \
  --budget 8 --budget-min 2 --budget-max 128 --eta-expand 0.01 --trace-csv build/B-small-off.csv
LC_ALL=C awk -f scripts/compare_refresh.awk docs/measurements/summary.csv \
  docs/measurements/medians.csv | cmp - docs/measurements/comparison.csv
LC_ALL=C awk -v profile=micro -v stride=10 -v reps=3 -f scripts/validate_runs.awk docs/measurements/summary.csv
LC_ALL=C awk -v profile=micro -v stride=10 -v reps=1 -v verify=1 -f scripts/validate_runs.awk docs/measurements/verified.csv
```

## 测试范围

`make test`、`make sanitize`、`make ubsan`在本机全部通过。覆盖原有测试、14个方案的库和CLI路径、空文件和短尾块、跨缓冲区分块、哈希命中的内容比较、失败或落选成本、单跳及多跳不变量、19,200次同预算差分搜索、300个版本的IPDPS行为对照、环形覆盖、内存压力、周期探测、双向预算变化和CSV统计恒等式。固定策略的74块漂移回归流在单跳下刷新一次，花费1,609 B，后续获得32次引用，存储量由205,871 B降到63,448 B。另覆盖32次快速命中恰好校准两次、周期1、关闭刷新、双跳边界和无界链。编译时启用`-Wall -Wextra`，C++另加`-Wpedantic`。

[基线回归](../tests/journal_baseline_tests.h)逐窗复算Finesse短子块的最大值，覆盖长度1、11、12、31、32、33、383、384、385和8192 B，并与独立Rabin实现核对N-Trans。专项断言包括SF空交集、Odess两个方向、Palantir层级优先与第一层禁插、Argus未命中不建桶、合法零值与空bin、19个bin、环形覆盖和满票后仍检查全部160个保留项。Ada用零准入阈值且无候选、被拒绝的两票候选、失败编码、成功载荷及带元数据的胜出样本检查基块读取、阈值和累计收益。

在`make sanitize`之外，用`build/san/bepro_journal`对4条完整输入流和14种方案分别执行`--verify-restore`，Gear Best-Fit使用`--exact-lz4-compare --sample-stride 10`。56次运行累计核验67,326个块，其中21,314个Delta，最大深度不超过1。首次检测在Finesse还原时发现xdelta3空段的指针运算错误，修复后独立COPY回归及全部检测通过。

控制器测试覆盖公式的平台与单调性、固定边际0.90的等号、10000个零复用成熟样本后的探测重启、衰减与迟到引用、容量检查、CLI别名和非法参数。测试从目录独立回放成熟权重与年龄边界，核对流级比率、累计引用、入表、刷新和链深。

- 192块版本流设$W=32$、`--cal-period 1000`、`--lz4-alpha 1`并固定预算。新版本的Delta约为独立成本的36%。没有周期校准时，叶子配对门槛仍使11个新版本成为锚点，后续复用165次，最大深度1。
- 104块突变流设$W=12,h=2,P_r=4$，使用精确配对并关闭准入与预算控制。ID 10、21、32的刷新没有后续引用。ID 43、54、65被抑制，ID 76触发一次探测，得到12次成熟前及边界引用和4次迟到引用。ID 103恢复正常刷新。全部块还原一致。默认$P_r=32$由控制器测试独立覆盖。

本机Darwin 27 ARM64搭配Apple Clang 17时，ASan启动会经dyld的栈块复制再次进入malloc。仅该组合的检测构建链接`tests/asan_darwin.c`，首次启动回调经无需分配的全局块转发。正常构建不加载此库。xdelta3改用标准offsetof、定长memcpy与逐段memcmp处理原先的空指针成员寻址和未对齐访问。ASan和UBSan同时启用且发现错误即停。本次未在Linux和x86_64上实跑。

## 真实七数据集与论文接入

1. 默认按`Scilab.bin LNX.bin CHM.bin WEB.bin VMS.bin SOF.bin SYN.bin`读取。每个文件按固定版本顺序拼接，保存版本清单，不额外压缩。当CHM和VMS都缺失且TAR和VM都存在时，脚本回退到`Scilab LNX TAR VM SOF SYN WEB`并保留原名。也可用`DATASETS`选择子集、指定标签与文件名。脚本先检查全部输入，再在当前节点串行运行。

```bash
make -j4 && make test && make sanitize && make ubsan && make check-algorithms
REPS=5 ORACLE_STRIDE=100 WINDOW=100 \
  scripts/run_tc_experiments.sh /data/bepro /results/tc-v2
REPS=1 ORACLE_STRIDE=100 WINDOW=100 VERIFY=1 \
  scripts/run_tc_experiments.sh /data/bepro /results/tc-v2-restore

# 空格分隔标签或标签与文件名的映射，裸标签默认补.bin
DATASETS='Scilab CHM=chm_backup.dat VMS=images.bin' REPS=5 \
  scripts/run_tc_experiments.sh /data/bepro /results/tc-selected
# 文件名含空格时使用逗号分隔
DATASETS='CHM=archive 01.dat,VMS=images.bin' REPS=1 VERIFY=1 \
  scripts/run_tc_experiments.sh /data/bepro /results/tc-custom
```

2. 核对`environment.txt`、`inputs.cksum`和每条流的`results/<dataset>/commands.sh`。`runs/`保留逐次汇总和窗口轨迹。主方案每轮先执行Dedup+LZ4，其余方案按奇偶轮正序、逆序交替。`standard`每轮运行13个主方案。`micro`每轮32个配置，`tc`每轮86个配置，后两者仅在第一轮额外运行一次Gear Best-Fit。步长仅决定何时枚举，单个样本的全部合格候选都要编码，热点可能使这一步开销很大。TC矩阵包括外部方案精确配对、`argus-6`、`ada-12`、`odess-first-min`、`odess-best-min`和BePro-J消融。

3. `summary.csv`保存单次结果，`medians.csv`给出各指标的中位数和范围，`comparison.csv`按重复配对比较IPDPS和三种刷新策略。TC五次重复每条流431行，七条流共3,017行，不含表头。还原验证独立运行。用同一份180,000 B测试输入的七个副本，按默认名称执行`REPS=1 VERIFY=1 ORACLE_STRIDE=10`得到609行，累计11,571次块校验。合并主表输出91行数据，分成4个浮动表。旧版七个名称和自定义双文件映射分别通过609和174个配置的流程检查。真实七条流尚未测量。

4. 真实实验完成后，把`docs/journal_v2_algorithms.tex`和真实结果根目录的`tc_main.tex`复制到论文项目的`generated/`。导言区加载`amsmath`和`algpseudocode`。合并主表每两个数据集生成一个`table*`，直接引入，标签为`tab:tc-main-1`至`tab:tc-main-4`。如需单流排版，`results/<dataset>/tc_main.tex`仅含`tabular`。主表各列单位依次为倍数、MiB/s、MiB/s、微秒、MiB、跳数。正文首次使用前定义$B,W,P,\lambda,M_{\rm meta},D_{\max},\theta,\phi,\beta,f,h,P_r,\alpha_L,P_{\rm cal}$。

```tex
\input{generated/journal_v2_algorithms}
\input{generated/tc_main}
```

5. 对`results/<dataset>/runs/exact.<rep>.trace.csv`，以`total_bytes`为横轴，按`DRR`、`theta_adapt`、`r_eff`、`r_fresh`、`anchor_refreshes`、`anchor_reuses`、`next_budget`、`mu1`、`probes1`和`search_share`绘制时序。区分`observed_gain_bytes`与全流`net_delta_pct`。用真实数据重算正文和摘要，复核单位、浮动位置与交叉引用。

### 真实数据需要检验的边界

- 对比Argus的6与12个bin，记录桶长、淘汰和检查次数。对比Odess的MAX与MIN，保持跨组布局。分层报告Palantir的First与Best，核对Ada和IPDPS在5与12特征下的尝试数、收益与P99。成对使用各方案的精确比较结果，隔离快速路径对基块集合的影响。
- 逐数据集对照`bepro-j`、`fixed-refresh`、`no-refresh`、`exact`、`exact-fixed`、`exact-no-refresh`，按相同版本顺序和链深复跑。报告刷新当次放弃字节、后续引用、净空间差和时延。检查独立压缩率切换后`lz4_ratio`的滞后与每档有效样本数，必要时冻结目录补测误选。
- TC脚本覆盖摊销安全系数1、1.1、1.25、1.5、2，关闭刷新、固定刷新边际0.10、0.20、0.30、0.40、0.50和1，校准周期1、4、8、16、32、64。分开比较高复用与低复用区间，检查阈值是否稳定，避免在报告数据上逐流择优。
- 分别核对深度1、2、4及无界模式下的链深、索引容量压力和`refresh_blocked`。生产恢复时延需要真实归档后端及冷读测试。单跳性质只约束依赖跳数。
- 分别报告新锚点首次复用距离、版本周期、从低复用切回后到第一次正常刷新的间隔。迟到引用按到达时记入成熟估计，旧锚点突发复用会暂时抬高$r_m$。应独立改变`WINDOW`检查窗口长度，同时记录该参数对检索预算和遥测粒度的影响。
- 真实数据保留原有时间顺序，用多轮配对差值和范围核对结论。四种合成流已参与控制器设计，不能充当独立留出集。尤其需要检验A类长间隔、D类突变和大索引下的内存与尾延迟。
