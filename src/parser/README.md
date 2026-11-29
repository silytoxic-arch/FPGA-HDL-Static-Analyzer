# parser

V1.0 的 `preprocessor` 支持条件编译、配置宏和 include 查找；`design_parser` 提供
注释/字符串感知 token 化、module/entity 定义、端口、parameter/generic 声明提取，
Verilog 参数化实例和 VHDL direct entity/component 实例及 override 形状提取，并保留来源位置。后续仍需
补充预处理、完整语法树、generate elaboration 和外部库绑定。`checkSyntax` 已覆盖括号、
注释、字符串和主要 Verilog/SystemVerilog 结构边界。

`semantic_analyzer` 为 Verilog/SV always/continuous assignment 和 VHDL process/concurrent
assignment 建立保守驱动模型，并对过程分支/循环及运行时三目/when-else guard 中的文字、括号、
逻辑连接和文字比较执行可证明的布尔常量求值，同时检查 Verilog/SV 分支、循环及三目 guard
中的赋值/自增/自减副作用、空条件分支、空 case
选择项、两个 HDL 的重复 catch-all、直接/常量索引/切片 selector 的 case 项位宽与 Verilog
无尺寸 choice 值域、相同形状操作数的常量移位范围与负 literal 移位量、除法/余数运算中的 literal 零分母，以及普通
`always` 的直接挂起点；只对已声明端口/信号产生多驱动、输入被驱动和输出未驱动诊断。
直接赋值位宽检查同时覆盖已知宽度信号、显式宽 literal、常量 selected source/target，以及
成员宽度均可求值的 Verilog/SystemVerilog 与 VHDL 简单拼接，并支持常量次数的 Verilog
复制拼接以及 VHDL 字符串/标量逻辑 literal 成员；动态/参数化复制次数、动态选择及复杂表达式
仍等待类型系统扩展。
过程条件的比较位宽检查复用静态 selector、literal 与拼接形状模型，覆盖两个 HDL 的
等值、不等值和关系运算；只有两侧表达式都能完整求宽时才报告，Verilog 移位符号明确排除。
条件范围覆盖分支、两个 HDL 的 while guard、Verilog/SystemVerilog for 的中间表达式、
括号包围、过程/连续赋值右侧、链式嵌套或外层控制表达式内的三目 guard，以及 VHDL
when-else 条件表达式。
完整括号条件外的逻辑取反和 SystemVerilog wildcard equality 也保留同一宽度分析语义。
`timing_analyzer` 同时识别 VHDL edge 函数与 `signal'event` + `'1'/'0'` 电平模板；其 VHDL
architecture 摘要由 analysis 层跨文件合并回唯一 entity，再统一执行
时钟/复位一致性、CDC/RDC 与同步器认证。


V1.4.250 新增独立 `frontend_preprocessor`，移植版本对应、带 ISC 许可的 Yosys
预处理器，恢复宏/include 展开后的文件与逻辑行。首批接入 5.2.1/.2/.4/.6/.12/.15
命名规则，物理源码规则不使用展开文本。`preprocessor` 的位置保持视图仍供未迁移的
模型使用；完整项目结构/语义、跨编译单元宏缓存及编译模式尚未完成统一迁移。
来源、限制和定位差异见 docs/native_rule_recovery_pass132.md。

V1.4.251 根据默认 read_hdl → read_verilog -sv 调用链补齐 YOSYS/SYNTHESIS
预定义；源码 undef/resetall 可删除它们。命名检查复用同批展开输入建立跨文件模块
计数，R-2-3 也迁移到展开输入。该索引不代表完整 AST 或共享工程宏缓存；
任何根文件展开失败时，要求唯一模块的命名规则保持未证明。

V1.4.252 引入 FrontendPreprocessorSession，按已证明的公开 parser/clear 边界建模。
GJB10157 分析按输入顺序共享源码宏缓存，跨分析隔离；每根配置宏重新应用，随后缓存合并。
Analyzer 只展开一次并把同份输入传给标准规则；物理投影使用入口处已定义名称和权威指令诊断。
显式输入/清单保持顺序，目录内部排序。其余工程模型中的独立预处理及投影内部 include
状态仍须迁移，不能据此宣称完整工程宏/AST 等价。

V1.4.253 在保留的展开逻辑五类条件分支出口记录只读状态及输出游标，不改变 HDL 输出。
单独的物理文件/行栈将记录绑定回根文件条件指令，修正 include 定义/取消宏后的物理投影；
line 指令只影响逻辑报告定位。无法唯一对应的控制流使物理结构保持未证明。
九个标准工程预处理入口复用同份上下文；显式 Verilog 顶层准入使用展开后的模块索引。
完整宏生成结构/语义 AST 仍须继续迁移。

V1.4.254 的 FrontendSourceView 区分展开解析位置与报告来源。通用 Verilog 模型在展开输入上
提取结构、语法/语义诊断及时序，先合并过程再映射全部嵌套位置，避免同一调用行合并不同过程。
整行文本和列/偏移一致性可证明时保留根文件精确坐标；宏/include/逻辑行或冲突快照保留未知偏移。
输入文件在读取时冻结文本，供头文件豁免使用；CRLF 主机转换不算内容冲突。
标准专用物理适配器仍消费各自可绑定源码的模型，并在工程级恢复实例关系；它们尚未全部迁移到
展开 AST，未命中保持人工复核，不把通用模型的映射偏移用来索引物理源码。

V1.4.255 将五项表达式/赋值/case 标准适配器迁移至展开输入；在检查结束后映射新增诊断，
默认参数准入使用所有展开根的实例覆盖集合，缺失展开根不能证明没有覆盖。其他物理适配器
仍保留各自边界，不把有界解析器等同于完整原生 AST。

V1.4.260 的 SourceLocationReport 显式区分是否证明精确 token；核心语法/语义及统一展开规则
另保留内部诊断身份，不能只因显示文件/行/列相同就合并不同事件。时钟/复位规则族与核心
复用同一解析坐标时序合并函数，身份字段不进入报告 schema。
