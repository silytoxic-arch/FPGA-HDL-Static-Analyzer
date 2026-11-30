#include "parser/frontend_preprocessor.h"
#include "analysis/analyzer.h"
#include "parser/design_parser.h"
#include "project/file_list.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <tuple>

#include "expanded_clock_reset_fixtures.inc"
#include "expanded_semantic_rule_fixtures.inc"
#include "expanded_port_top_fixtures.inc"

int main() {
    using namespace fpga;
    int failures=0,checks=0;
    const auto check=[&](bool okay,const char* label){++checks;if(!okay){++failures;std::cerr<<"FAIL "<<label<<'\n';}};
    const auto base=std::filesystem::temp_directory_path()/
        ("fpga-frontend-unit-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(base);
    struct Cleanup { std::filesystem::path path;~Cleanup(){std::error_code ec;std::filesystem::remove_all(path,ec);} } cleanup{base};
    const auto root=base/"top.sv";
    const auto run=[&](const std::string& text,const parser::PreprocessorOptions& options=parser::PreprocessorOptions{},
                       const parser::FrontendPreprocessorLimits& limits=parser::FrontendPreprocessorLimits{}) {
        return parser::expandFrontendSource(core::SourceFile(root,core::HdlLanguage::SystemVerilog,text),options,limits);
    };
    const auto names=[](const parser::FrontendPreprocessorResult& out) {
        std::vector<std::string> result;
        for(const auto& token:parser::tokenize(out.source)) result.push_back(token.text);
        return result;
    };
    const auto has=[&](const auto& out,std::string_view value) {
        const auto all=names(out);return std::find(all.begin(),all.end(),value)!=all.end();
    };
    const auto origin=[](const auto& out,std::string_view value) {
        for(const auto& token:parser::tokenize(out.source)) if(token.text==value) return out.origin(token.line);
        return core::SourceLocation{};
    };
    auto out=run("`define DECL wire bad__;\nmodule m;\n`DECL\nendmodule\n");
    check(out.issues.empty()&&has(out,"bad__"),"a macro invocation at the start of a physical line expands");
    check(origin(out,"bad__").file==root&&origin(out,"bad__").line==3,"macro body uses frontend invocation line, not define line");
    out=run("`define A bad__\n`define B `A\nmodule m;wire `B;endmodule\n");
    check(out.issues.empty()&&has(out,"bad__"),"nested object macros expand transitively");
    out=run("`define ID(x) x\nmodule m;wire `ID(bad__);endmodule\n");
    check(out.issues.empty()&&has(out,"bad__"),"function-like formal substitution");
    out=run("`define ID(x=bad__) x\nmodule m;wire `ID();endmodule\n");
    check(out.issues.empty()&&has(out,"bad__"),"empty supplied argument uses a default");
    out=run("`define ID(x=) x\nmodule m;`ID() wire good;endmodule\n");
    check(out.issues.empty()&&has(out,"good"),"empty defaults are not treated as missing required arguments");
    out=run("`define JOIN(a,b) a``b\nmodule m;wire `JOIN(bad,__);endmodule\n");
    check(out.issues.empty()&&has(out,"bad__"),"token pasting produces a new identifier");
    out=run("`define TEXT(x) `\"x`\"\nmodule m;initial $display(`TEXT(hello));endmodule\n");
    check(out.issues.empty()&&has(out,"\"hello\""),"macro string quotation substitutes formals");
    out=run("`define ID(x) x\nmodule m;initial $display(`ID({1,2,(3+4)}));endmodule\n");
    check(out.issues.empty()&&has(out,"display")==false&&has(out,"$display"),"nested braces and parentheses retain commas in one argument");
    out=run("`define NAME first__\n`undef NAME\n`define NAME second__\nmodule m;wire `NAME;endmodule\n");
    check(out.issues.empty()&&has(out,"second__")&&!has(out,"first__"),"undef and later definitions are ordered");
    out=run("`ifdef ENABLED\nmodule yes;wire bad__;endmodule\n`else\nmodule no;endmodule\n`endif\n",{{},{"ENABLED=1"}});
    check(out.issues.empty()&&has(out,"yes")&&!has(out,"no"),"configured definitions select branches");
    out=run("/*\n`define HIDDEN 1\n*/\n`ifdef HIDDEN\nmodule no;endmodule\n`else\nmodule yes;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"yes")&&!has(out,"no"),"directives inside multiline comments have no effect");
    out=run("module m;initial $display(\"`UNKNOWN `file_push file\");endmodule\n");
    check(out.issues.empty(),"macro and file-stack spellings inside ordinary strings remain literal");
    out=run("`define LONG \\\n wire first__; \\\n wire second_;\nmodule m;\n`LONG\nendmodule\n");
    check(out.issues.empty()&&origin(out,"first__").line==5&&origin(out,"second_").line==5,
          "continued definitions retain line counts and expand on one invocation line");
    out=run("`define ID(x) wire x;\nmodule m;\n`ID(\nbad__\n)\nendmodule\n");
    check(out.issues.empty()&&origin(out,"bad__").line==5,"multiline actuals preserve native post-argument line counter");
    {std::ofstream f(base/"body.vh");f<<"wire included__;\n";}
    out=run("module m;\n`include \"body.vh\"\nwire after_;\nendmodule\n");
    check(out.issues.empty()&&origin(out,"included__").file==base/"body.vh"&&origin(out,"included__").line==1,
          "include declarations use their physical file and line");
    check(origin(out,"after_").file==root&&origin(out,"after_").line==3,"file_pop restores the parent physical line");
    {std::ofstream f(base/"inner.vh");f<<"wire nested__;\n";}
    {std::ofstream f(base/"outer.vh");f<<"`include \"inner.vh\"\nwire outer_;\n";}
    out=run("module m;`include \"outer.vh\"\nwire final_;endmodule\n");
    check(out.issues.empty()&&origin(out,"nested__").file==base/"inner.vh"&&origin(out,"outer_").line==2&&origin(out,"final_").line==2,
          "nested inline include stacks restore both inner and outer sources");
    {std::ofstream f(base/"defs.vh");f<<"`define ACTIVE 1\n`define NAME from_header__\n";}
    out=run("`include \"defs.vh\"\n`ifdef ACTIVE\nmodule m;wire `NAME;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"from_header__")&&origin(out,"from_header__").file==root&&origin(out,"from_header__").line==3,
          "header macro definitions affect parent branches and expansion, with caller location");
    out=run("`define HEADER \"body.vh\"\nmodule m;`include `HEADER\nendmodule\n");
    check(out.issues.empty()&&has(out,"included__"),"include filenames can be macro-expanded");
    std::filesystem::create_directories(base/"includes");
    {std::ofstream f(base/"includes"/"only.vh");f<<"wire from_path__;\n";}
    out=run("module m;`include \"only.vh\"\nendmodule\n",{{base/"includes"},{}});
    check(out.issues.empty()&&has(out,"from_path__"),"configured include directories are searched");
    const auto unicode=std::filesystem::path(u8"中文目录");std::filesystem::create_directories(base/unicode);
    {std::ofstream f(base/unicode/"body.vh");f<<"wire unicode__;\n";}
    out=run("module m;`include \"中文目录/body.vh\"\nendmodule\n");
    check(out.issues.empty()&&origin(out,"unicode__").file==base/unicode/"body.vh","UTF-8 include paths retain their physical source on all hosts");
    out=run("`line 40 \"virtual.sv\" 0\nmodule m;wire virtual__;endmodule\n");
    check(out.issues.empty()&&origin(out,"virtual__").file=="virtual.sv"&&origin(out,"virtual__").line==40,"line directive follows the retained lexer counter");
    out=run("`default_nettype none module m;wire same_line__;endmodule\n");
    check(out.issues.empty()&&has(out,"same_line__"),"default_nettype consumes only its argument, not later declarations");
    out=run("module m;wire `MISSING;endmodule\n");check(!out.issues.empty(),"undefined macros do not become successful frontend input");
    out=run("`include \"missing_file_132.vh\"\n");check(!out.issues.empty(),"missing include markers become diagnostics");
    out=run("`define ID(x,y) x\nmodule m;wire `ID(a);endmodule\n");check(!out.issues.empty(),"missing required macro arguments fail closed");
    out=run("`define ID(x,x) x\n");check(!out.issues.empty(),"duplicate macro formals fail closed");
    out=run("`ifdef OPEN\nmodule m;endmodule\n");check(!out.issues.empty(),"unterminated conditionals fail closed");
    out=run("`define LOOP `LOOP\n`LOOP\n",{}, {2000,1024*1024,16,32});check(!out.issues.empty(),"recursive macros are bounded by expansion operations");
    {std::ofstream f(base/"cycle.vh");f<<"`include \"cycle.vh\"\n";}
    out=run("`include \"cycle.vh\"\n",{}, {100000,1024*1024,8,32});check(!out.issues.empty(),"recursive include depth is bounded");
    out=run("`define BIG abcdefghijklmnopqrstuvwxyz\n`BIG\n",{}, {100000,8,8,32});check(!out.issues.empty(),"input/output byte budget is enforced");
    out=run("`define BIG "+std::string(6000,'a')+"\n`BIG\n",{}, {100000,4096,8,32});
    check(!out.issues.empty()&&out.issues.front().message.find("展开结果超过大小限制")!=std::string::npos,
          "expanded output budget is distinct from permitted physical input bytes");
    parser::FrontendPreprocessorLimits inputLimit;inputLimit.maxInputBytes=8;
    out=run("module exceeds_input;endmodule\n",{},inputLimit);
    check(!out.issues.empty()&&out.issues.front().message.find("输入大小限制")!=std::string::npos,
          "physical input byte limits fail visibly without guessing a source line");
    out=run("`define F(x) `F(x)\nmodule m;`F(value) endmodule\n",{}, {100000,1024*1024,16,8});
    check(!out.issues.empty()&&out.issues.front().message.find("递归展开或嵌套过深")!=std::string::npos&&
          out.issues.front().location.line==0,"recursive function macro state is bounded and unknown diagnostic lines remain zero");
    {std::ofstream f(base/"guarded.vh");f<<"`ifndef GUARDED_132\n`define GUARDED_132\n`include \"guarded.vh\"\nwire guarded__;\n`endif\n";}
    out=run("module m;`include \"guarded.vh\"\nendmodule\n");
    const auto guardedNames=names(out);
    check(out.issues.empty()&&std::count(guardedNames.begin(),guardedNames.end(),"guarded__")==1,
          "legal include guards stop recursive inclusion without discarding the active declaration");
    out=run("module recovered;wire clean;endmodule\n");check(out.issues.empty()&&has(out,"clean"),"failed expansions leave no token state in the next call");
    std::vector<std::future<bool>> jobs;
    for(int i=0;i<8;++i) jobs.push_back(std::async(std::launch::async,[&,i]{
        const auto name="private_"+std::to_string(i);
        const auto value=run("`define NAME "+name+"\nmodule m;wire `NAME;endmodule\n");
        return value.issues.empty()&&has(value,name);
    }));
    for(auto& job:jobs) check(job.get(),"parallel analyzer calls do not share macro/token state");
    auto projected=parser::preprocess({root,core::HdlLanguage::SystemVerilog,
        "/*\n`include \"does_not_exist.vh\"\n`define COMMENT_ONLY\n*/\n`ifdef COMMENT_ONLY\nmodule no;endmodule\n`else\nmodule yes;endmodule\n`endif\n"});
    check(projected.issues.empty()&&projected.source.content().find("module no;")==std::string::npos&&
        projected.source.content().find("module yes;")!=std::string::npos,
        "position-preserving input also ignores directives hidden in comments");
    projected=parser::preprocess({root,core::HdlLanguage::SystemVerilog,
        "`define HEADER \"body.vh\"\nmodule m;\n`include `HEADER\nendmodule\n"});
    check(projected.issues.empty(),"legacy include validation does not reject a legal macro filename");
    std::filesystem::create_directories(base/"cwd");
    {std::ofstream f(base/"cwd"/"cwd_only.vh");f<<"wire from_cwd__;\n";}
    {
        const auto before=std::filesystem::current_path();
        struct Restore {std::filesystem::path path;~Restore(){std::error_code ec;std::filesystem::current_path(path,ec);}} restore{before};
        std::filesystem::current_path(base/"cwd");
        out=run("module m;`include \"cwd_only.vh\"\nendmodule\n");
        projected=parser::preprocess({root,core::HdlLanguage::SystemVerilog,"`include \"cwd_only.vh\"\n"});
        check(out.issues.empty()&&projected.issues.empty()&&has(out,"from_cwd__"),
              "both source paths honor the native initial working-directory include lookup");
    }
    const auto lint=[&](std::string text) {
        analysis::AnalysisOptions options;options.standardId="GJB10157-2021";
        return analysis::Analyzer(options).analyzeSource({root,core::HdlLanguage::SystemVerilog,std::move(text)});
    };
    const auto count=[](const auto& result,std::string_view rule) {
        return std::count_if(result.violations.begin(),result.violations.end(),[&](const auto& item){return item.ruleId==rule;});
    };
    auto linted=lint("`define NAME bad__\nmodule m;wire `NAME;endmodule\n");
    check(count(linted,"GJB10157.5.2.2")==1&&std::any_of(linted.violations.begin(),linted.violations.end(),[&](const auto& item){
        return item.ruleId=="GJB10157.5.2.2"&&item.file==root&&item.line==2&&item.column==1&&
            item.message=="bad__:禁止命名中使用连续的\"__\"";
    }),"R-2-2 macro-generated declaration retains native text, source line and absent-column fallback");
    linted=lint("`define ID(x) x\nmodule m;wire `ID(_bad_);endmodule\n");
    check(count(linted,"GJB10157.5.2.1")==1&&count(linted,"GJB10157.5.2.2")==1,
          "macro-generated names independently reach first-byte and trailing-underscore predicates");
    linted=lint("module m;\n`include \"body.vh\"\nendmodule\n");
    check(count(linted,"GJB10157.5.2.2")==1&&std::any_of(linted.violations.begin(),linted.violations.end(),[&](const auto& item){
        return item.ruleId=="GJB10157.5.2.2"&&item.file==base/"body.vh"&&item.line==1&&item.column==1;
    }),"include-generated declarations report the actual included file rather than the root source");
    linted=lint("`include \"defs.vh\"\n`ifdef ACTIVE\nmodule m;wire `NAME;endmodule\n`endif\n");
    check(count(linted,"GJB10157.5.2.2")==1,"macros defined in headers select and name root declarations end to end");
    linted=lint("`define DECL wire a__;wire b_;\nmodule m;\n`DECL\nendmodule\n");
    check(count(linted,"GJB10157.5.2.2")==2&&std::count_if(linted.violations.begin(),linted.violations.end(),[](const auto& item){
        return item.ruleId=="GJB10157.5.2.2"&&item.line==3;
    })==2,"multiple macro-generated declarations preserve per-node report multiplicity on one source line");
    linted=lint("module m;wire `UNKNOWN;endmodule\n");
    check(count(linted,"PP-FRONTEND-DIRECTIVE")>0&&count(linted,"GJB10157.5.2.2")==0,
          "failed expansion is visible and does not fabricate a target-rule match");
    check(std::any_of(linted.standardAssessments.begin(),linted.standardAssessments.end(),[](const auto& item){
        return item.clauseId=="GJB10157.5.2.2"&&item.state==analysis::StandardRuleState::ManualReviewRequired;
    }),"failed or alarm-free frontend input never becomes automatic compliance");
    linted=lint("`define HEADER \"body.vh\"\nmodule m;\n`include `HEADER\nendmodule\n");
    check(count(linted,"GJB10157.5.2.2")==1&&count(linted,"PP-INVALID-DIRECTIVE")==0,
        "macro include diagnostics agree with the expanded naming source");
    linted=lint("module first;`include \"body.vh\"\nendmodule\nmodule second;`include \"body.vh\"\nendmodule\n");
    check(count(linted,"GJB10157.5.2.2")==2,"identical included declarations in distinct module owners keep both native node reports");
    linted=lint("`define MAKE module same;wire duplicate__;endmodule\n`MAKE\n`MAKE\n");
    check(count(linted,"GJB10157.5.2.2")==0,"macro-generated duplicate module groups retain the recovered unique-module gate");
    linted=lint("`define NAME VDD\nmodule valid_module;wire `NAME;endmodule\n");
    check(count(linted,"GJB10157.5.2.4")==1,"macro-generated power names retain their independent native predicate");
    linted=lint("`define NAME x\nmodule valid_module;wire `NAME;endmodule\n");
    check(count(linted,"GJB10157.5.2.12")==1,"macro-generated short names retain fixed name-length limits");
    linted=lint("`define NAME lower_param\nmodule valid_module;parameter `NAME=1;endmodule\n");
    check(count(linted,"GJB10157.5.2.15")==1,"macro-generated parameters use the native constant naming-case selector");
    linted=lint("`define UPPER Data\n`define LOWER data\nmodule valid_module;wire `UPPER, `LOWER;endmodule\n");
    check(count(linted,"GJB10157.5.2.6")==1,"macro-generated case-only collisions retain module-local name comparison");
    out=run("`ifdef SYNTHESIS\nmodule active;wire synth_name;endmodule\n`else\nmodule inactive;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&!has(out,"inactive"),
          "default native read_hdl selects SYNTHESIS, not simulation-only branches");
    out=run("`ifdef YOSYS\nmodule active;endmodule\n`endif\n`ifdef FORMAL\nmodule formal_only;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&!has(out,"formal_only"),"default tool macro exists without inventing FORMAL mode");
    out=run("module m;localparam VALUE=`SYNTHESIS;endmodule\n",{{},{"SYNTHESIS=0"}});
    check(out.issues.empty()&&has(out,"1")&&!has(out,"0"),"implicit SYNTHESIS is applied after configured defines as in native execute");
    for(const auto directive:{"`undef SYNTHESIS\n","`resetall\n"}) {
        const auto text=std::string(directive)+"`ifdef SYNTHESIS\nmodule inactive;endmodule\n`else\nmodule active;endmodule\n`endif\n";
        out=run(text);projected=parser::preprocess({root,core::HdlLanguage::SystemVerilog,text});
        check(out.issues.empty()&&has(out,"active")&&!has(out,"inactive")&&
              projected.source.content().find("module active;")!=std::string::npos&&
              projected.source.content().find("module inactive;")==std::string::npos,
              "source undef/resetall removes default macros in both input paths");
    }
    linted=lint("`ifdef SYNTHESIS\nmodule valid_module;wire bad__;endmodule\n`else\nmodule valid_module;wire good_name;endmodule\n`endif\n");
    check(count(linted,"GJB10157.5.2.2")==1,"default synthesis branch reaches naming checks end to end");
    linted=lint("`define NAME SIGNAL\nmodule valid_module;wire `NAME;endmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1&&std::any_of(linted.violations.begin(),linted.violations.end(),[&](const auto& item){
        return item.ruleId=="GJB10157.5.2.3"&&item.file==root&&item.line==2&&item.column==1&&
            item.message=="禁止使用VHDL关键字同名的SIGNAL"&&item.severity==analysis::Severity::Error;
    }),"R-2-3 macro names retain exact category text, severity and invocation line");
    {std::ofstream f(base/"keyword.vh");f<<"wire SIGNAL;\n";}
    linted=lint("module valid_module;\n`include \"keyword.vh\"\nendmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1&&std::any_of(linted.violations.begin(),linted.violations.end(),[&](const auto& item){
        return item.ruleId=="GJB10157.5.2.3"&&item.file==base/"keyword.vh"&&item.line==1;
    }),"R-2-3 included names use the established lexer origin policy");
    linted=lint("`define MAKE module valid_module;wire SIGNAL;endmodule\n`MAKE\n");
    check(count(linted,"GJB10157.5.2.3")==1,"macro-created module roots enter the expanded owner index");
    {std::ofstream f(base/"keyword_defs.vh");f<<"`define ACTIVE_KEYWORD\n`define NAME SIGNAL\n";}
    linted=lint("`include \"keyword_defs.vh\"\n`ifdef ACTIVE_KEYWORD\nmodule valid_module;wire `NAME;endmodule\n`endif\n");
    check(count(linted,"GJB10157.5.2.3")==1,"header-defined conditionals no longer depend on the unexpanded structure index");
    const auto multi=[&](std::string a,std::string b) {
        analysis::AnalysisOptions options;options.standardId="GJB10157-2021";
        return analysis::Analyzer(options).analyzeSources({
            {root,core::HdlLanguage::SystemVerilog,std::move(a)},
            {base/"other.sv",core::HdlLanguage::SystemVerilog,std::move(b)}});
    };
    const std::string namesBody="wire _bad__,SIGNAL,VDD,x,Data,data;";
    linted=multi("module shared;"+namesBody+"endmodule\n","module shared;"+namesBody+"endmodule\n");
    for(const auto rule:{"GJB10157.5.2.1","GJB10157.5.2.2","GJB10157.5.2.3",
                         "GJB10157.5.2.4","GJB10157.5.2.6","GJB10157.5.2.12"})
        check(count(linted,rule)==0,"duplicate owner groups across files suppress only rules with the recovered uniqueness gate");
    linted=multi("`define MAKE module shared;wire SIGNAL;endmodule\n`MAKE\n",
                 "module shared;wire SIGNAL;endmodule\nmodule unique_owner;wire SIGNAL;endmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1&&std::any_of(linted.violations.begin(),linted.violations.end(),[&](const auto& item){
        return item.ruleId=="GJB10157.5.2.3"&&item.file==base/"other.sv";
    }),"macro-created duplicate groups do not suppress a different unique owner");
    {std::ofstream f(base/"module.vh");f<<"module shared;wire SIGNAL;endmodule\n";}
    linted=multi("`include \"module.vh\"\n","module shared;wire SIGNAL;endmodule\n");
    check(count(linted,"GJB10157.5.2.3")==0,"included module roots participate in cross-file duplicate groups");
    linted=multi("module unique_owner;wire SIGNAL;endmodule\n","`ifdef NEVER_DEFINED\nmodule unique_owner;endmodule\n`endif\n");
    check(count(linted,"GJB10157.5.2.3")==1,"inactive roots do not manufacture duplicate owners");
    linted=multi("module unique_owner;wire SIGNAL;endmodule\n","`UNKNOWN\n");
    check(count(linted,"GJB10157.5.2.3")==0&&count(linted,"PP-FRONTEND-DIRECTIVE")>0,
        "an unexpanded source leaves the global owner index unproved, not uniquely bound by omission");
    check(std::any_of(linted.standardAssessments.begin(),linted.standardAssessments.end(),[](const auto& item){
        return item.clauseId=="GJB10157.5.2.3"&&item.state==analysis::StandardRuleState::ManualReviewRequired;
    }),"an unknown project owner index never certifies keyword compliance");
    linted=lint("module valid_module;wire SIGNAL;endmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1,"a failed prior project does not poison the next analysis owner index");
    linted=multi("module shared;parameter lower_name=1;endmodule\n",
                 "module shared;parameter other_lower=1;endmodule\n");
    check(count(linted,"GJB10157.5.2.15")==0,
        "A-2-5 native entry also requires a unique AST module, across physical roots");
    linted=multi("module shared;parameter lower_name=1;endmodule\n",
                 "module shared;endmodule\nmodule unique_owner;parameter other_lower=1;endmodule\n");
    check(count(linted,"GJB10157.5.2.15")==1,
        "A-2-5 duplicate suppression preserves a different unique module and its own declaration selector");
    parser::FrontendPreprocessorSession session;
    const auto step=[&](std::string text,const parser::PreprocessorOptions& options=parser::PreprocessorOptions{}) {
        return session.expand({root,core::HdlLanguage::SystemVerilog,std::move(text)},options);
    };
    out=step("`define SHARED_NAME from_first__\n`define SHARED_ACTIVE\n");
    check(out.issues.empty(),"definition-only roots are valid session inputs");
    out=step("`ifdef SHARED_ACTIVE\nmodule active;wire `SHARED_NAME;endmodule\n`else\nmodule inactive;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"from_first__")&&has(out,"active")&&!has(out,"inactive"),
        "a later root consumes definitions and conditional state from the previous root");
    check(std::find(out.initialMacroNames.begin(),out.initialMacroNames.end(),"SHARED_ACTIVE")!=out.initialMacroNames.end(),
        "initial macro snapshot records the merged native defined-name set");
    projected=parser::preprocess({root,core::HdlLanguage::SystemVerilog,
        "`ifdef SHARED_ACTIVE\nmodule active;wire `SHARED_NAME;endmodule\n`else\nmodule inactive;endmodule\n`endif\n"},{},&out);
    check(projected.issues.empty()&&projected.source.content().find("module active;")!=std::string::npos&&
        projected.source.content().find("module inactive;")==std::string::npos,
        "physical-position projection uses the same inherited branch configuration");
    out=step("`define ID(x=default__) wire x;\n");
    out=step("module m;`ID() endmodule\n");
    check(out.issues.empty()&&has(out,"default__"),"function bodies and formal defaults survive into a later root");
    out=step("`define JOIN(a,b) a``b\n");
    out=step("module m;wire `JOIN(joined,__);endmodule\n");
    check(out.issues.empty()&&has(out,"joined__"),"cached function macros preserve argument substitution and pasting");
    out=step("`undef SHARED_NAME\n`undef SHARED_ACTIVE\n");
    out=step("`ifdef SHARED_ACTIVE\nmodule inactive;endmodule\n`else\nmodule active;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&!has(out,"inactive"),"undef in one root updates the next root's cache");
    out=step("module m;wire `SHARED_NAME;endmodule\n");
    check(!out.issues.empty(),"an undefined cached body is not resurrected in the next root");
    session.reset();
    out=step("`ifdef SHARED_ACTIVE\nmodule inactive;endmodule\n`else\nmodule active;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&!has(out,"inactive"),"explicit reset clears session source definitions");
    out=step("`define NAME from_cache__\n");
    out=step("module m;wire `NAME;endmodule\n",{{},{"NAME=from_config"}});
    check(out.issues.empty()&&has(out,"from_cache__")&&!has(out,"from_config"),"cached source definitions take precedence over configured pre-defines");
    session.reset();
    out=step("module first;endmodule\n",{{},{"CONFIG_ONLY"}});
    out=step("`ifdef CONFIG_ONLY\nmodule inactive;endmodule\n`else\nmodule active;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&!has(out,"inactive"),"configured definitions are not silently persisted as source cache entries");
    out=step("`undef CONFIG_ONLY\n",{{},{"CONFIG_ONLY"}});
    out=step("`ifdef CONFIG_ONLY\nmodule active;endmodule\n`endif\n",{{},{"CONFIG_ONLY"}});
    check(out.issues.empty()&&has(out,"active"),"the next read command reapplies its configured definitions after a prior source undef");
    out=step("`define OLD_NAME old__\n`resetall\n");
    out=step("`ifdef OLD_NAME\nmodule inactive;endmodule\n`else\nmodule active;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&!has(out,"inactive"),"resetall clears the shared cache for later roots");
    out=step("`ifdef SYNTHESIS\nmodule active;endmodule\n`endif\n`ifdef YOSYS\nmodule tool_default;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"active")&&has(out,"tool_default"),"new read commands restore implicit defaults after resetall");
    out=step("`define SYNTHESIS 0\n");
    out=step("module m;localparam VALUE=`SYNTHESIS;endmodule\n");
    check(out.issues.empty()&&has(out,"0")&&!has(out,"1"),"source-cached SYNTHESIS overrides the next command's implicit definition at cache merge");
    session.reset();
    out=step("module m;localparam VALUE=`YOSYS;endmodule\n",{{},{"YOSYS=0"}});
    check(out.issues.empty()&&has(out,"0"),"a clear boundary does not inject an extra cache entry over an explicit configured YOSYS value");
    out=step("`include \"defs.vh\"\n");
    out=step("`ifdef ACTIVE\nmodule m;wire `NAME;endmodule\n`endif\n");
    check(out.issues.empty()&&has(out,"from_header__"),"header definitions are retained across root boundaries");
    session.reset();
    {std::ofstream f(base/"once.vh");f<<"`ifndef ONCE_SESSION\n`define ONCE_SESSION\nmodule once_owner;wire SIGNAL;endmodule\n`endif\n";}
    out=step("`include \"once.vh\"\n");
    check(out.issues.empty()&&has(out,"once_owner"),"first session include enters a guarded header");
    out=step("`include \"once.vh\"\n");
    check(out.issues.empty()&&!has(out,"once_owner"),"a later root observes the previous include guard");
    session.reset();
    out=step("`include \"once.vh\"\n");
    check(out.issues.empty()&&has(out,"once_owner"),"reset reopens include guards for a new import session");
    out=step("`UNKNOWN\n");
    check(!out.issues.empty(),"failed session expansion is visible");
    session.reset();
    out=step("module recovered;endmodule\n");
    check(out.issues.empty()&&has(out,"recovered"),"reset after a failure leaves no stale token or macro state");
    linted=multi("`define NAME SIGNAL\n","module second_owner;\nwire `NAME;\nendmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1&&std::any_of(linted.violations.begin(),linted.violations.end(),[&](const auto& item){
        return item.ruleId=="GJB10157.5.2.3"&&item.file==base/"other.sv"&&item.line==2&&item.column==1;
    }),"cross-root cached macro declarations report the consuming source and line");
    linted=multi("`define ACTIVE_PROJECT\n",
        "`ifdef ACTIVE_PROJECT\nmodule active_owner;wire bad__;endmodule\n`else\nmodule inactive_owner;wire good_name;endmodule\n`endif\n");
    check(count(linted,"GJB10157.5.2.2")==1&&std::any_of(linted.structure.begin(),linted.structure.end(),[](const auto& unit){return unit.name=="active_owner";})&&
        std::none_of(linted.structure.begin(),linted.structure.end(),[](const auto& unit){return unit.name=="inactive_owner";}),
        "generic structure and naming use the same inherited root-entry conditional state");
    linted=multi("`define HEADER \"keyword.vh\"\n","module owner;\n`include `HEADER\nendmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1&&std::none_of(linted.violations.begin(),linted.violations.end(),[](const auto& item){return item.ruleId.starts_with("PP-");}),
        "macro include filenames from an earlier root are not revalidated in an isolated cache");
    linted=multi("`include \"once.vh\"\n","`include \"once.vh\"\n");
    check(count(linted,"GJB10157.5.2.3")==1,"project include guards prevent a fabricated duplicate-module group");
    linted=multi("`define MAKE module shared;wire SIGNAL;endmodule\n",
                 "`MAKE\n`MAKE\nmodule unique_owner;wire SIGNAL;endmodule\n");
    check(count(linted,"GJB10157.5.2.3")==1,"cached function-free module macros preserve duplicate exclusion and a unique sibling");
    linted=multi("`define SHARED_NAME SIGNAL\n`undef SHARED_NAME\n","module second_owner;wire `SHARED_NAME;endmodule\n");
    check(count(linted,"PP-FRONTEND-DIRECTIVE")>0&&count(linted,"GJB10157.5.2.3")==0,
        "an undefined cross-root macro remains an unresolved project input");
    linted=multi("module first_owner;wire `NAME;endmodule\n","`define NAME SIGNAL\n");
    check(count(linted,"PP-FRONTEND-DIRECTIVE")>0&&count(linted,"GJB10157.5.2.3")==0,
        "processing order is explicit; later definitions are not invented before use");
    linted=lint("module standalone;wire `NAME;endmodule\n");
    check(count(linted,"PP-FRONTEND-DIRECTIVE")>0,"a new Analyzer invocation cannot see the prior project's cache");
    jobs.clear();
    for(int i=0;i<8;++i) jobs.push_back(std::async(std::launch::async,[&,i] {
        parser::FrontendPreprocessorSession privateSession;
        const auto name="session_private_"+std::to_string(i);
        auto first=privateSession.expand({root,core::HdlLanguage::SystemVerilog,"`define NAME "+name+"\n"});
        const auto second=privateSession.expand({root,core::HdlLanguage::SystemVerilog,"module m;wire `NAME;endmodule\n"});
        return first.issues.empty()&&second.issues.empty()&&has(second,name);
    }));
    for(auto& job:jobs) check(job.get(),"parallel project sessions preserve private caches across multiple calls");
    const auto orderDir=base/"ordered_inputs";std::filesystem::create_directories(orderDir);
    {std::ofstream f(orderDir/"z_defs.sv");f<<"`define ORDERED_NAME SIGNAL\n";}
    {std::ofstream f(orderDir/"a_use.sv");f<<"module ordered_owner;wire `ORDERED_NAME;endmodule\n";}
    analysis::AnalysisOptions orderedOptions;orderedOptions.standardId="GJB10157-2021";
    linted=analysis::Analyzer(orderedOptions).analyzePaths({orderDir/"z_defs.sv",orderDir/"a_use.sv",orderDir/"z_defs.sv"});
    check(count(linted,"GJB10157.5.2.3")==1&&linted.filesAnalyzed==2&&
        std::none_of(linted.violations.begin(),linted.violations.end(),[](const auto& item){return item.ruleId.starts_with("PP-");}),
        "path imports preserve explicit definition-before-use order and first occurrence deduplication");
    linted=analysis::Analyzer(orderedOptions).analyzePaths({orderDir});
    check(count(linted,"PP-FRONTEND-DIRECTIVE")>0&&count(linted,"GJB10157.5.2.3")==0,
        "directory input remains deterministic path order, without inventing macro dependencies");
    {std::ofstream f(orderDir/"ordered.f");f<<"z_defs.sv\na_use.sv\n";}
    const auto listed=project::loadFileList(orderDir/"ordered.f");
    linted=analysis::Analyzer(orderedOptions).analyzePaths(listed.inputs);
    check(listed.errors.empty()&&count(linted,"GJB10157.5.2.3")==1,
        "simulator file-list import retains definition-before-use order through the analyzer");
    const analysis::Analyzer reusedAnalyzer(orderedOptions);
    linted=reusedAnalyzer.analyzeSources({{root,core::HdlLanguage::SystemVerilog,"`define SHOULD_NOT_LEAK SIGNAL\n"}});
    linted=reusedAnalyzer.analyzeSource({root,core::HdlLanguage::SystemVerilog,"module standalone;wire `SHOULD_NOT_LEAK;endmodule\n"});
    check(count(linted,"PP-FRONTEND-DIRECTIVE")>0&&count(linted,"GJB10157.5.2.3")==0,
        "even reuse of the same Analyzer object starts a fresh import session per call");
    {std::ofstream f(base/"flags.vh");f<<"`define FROM_HEADER\n";}
    const std::string includeBranch="`include \"flags.vh\"\n`ifdef FROM_HEADER\nmodule active_owner;wire bad__;endmodule\n`else\nmodule inactive_owner;wire clean_name;endmodule\n`endif\n";
    linted=lint(includeBranch);
    check(count(linted,"GJB10157.5.2.2")==1&&linted.structure.size()==1&&linted.structure.front().name=="active_owner"&&
        linted.structure.front().location.line==3,
        "same-root include definitions select the same physical structure and expanded naming branch");
    analysis::AnalysisOptions topOptions;topOptions.standardId="GJB10157-2021";topOptions.topModule="active_owner";
    linted=analysis::Analyzer(topOptions).analyzeSource({root,core::HdlLanguage::SystemVerilog,includeBranch});
    check(linted.errors.empty()&&count(linted,"GJB10157.5.2.2")==1,"explicit active top is admitted after include-defined conditional compilation");
    topOptions.topModule="inactive_owner";
    linted=analysis::Analyzer(topOptions).analyzeSource({root,core::HdlLanguage::SystemVerilog,includeBranch});
    check(!linted.errors.empty(),"inactive conditional roots cannot become an explicitly selected top");
    {std::ofstream f(base/"undo.vh");f<<"`undef CHOICE\n";}
    linted=lint("`define CHOICE\n`include \"undo.vh\"\n`ifdef CHOICE\nmodule wrong;endmodule\n`else\nmodule correct;wire bad__;endmodule\n`endif\n");
    check(linted.structure.size()==1&&linted.structure.front().name=="correct"&&count(linted,"GJB10157.5.2.2")==1,
        "included undef changes the later physical conditional branch");
    {std::ofstream f(base/"branch_flags.vh");f<<"`ifdef SYNTHESIS\n`define SECOND_CHOICE\n`endif\n";}
    linted=lint("`include \"branch_flags.vh\"\n`ifdef FIRST_CHOICE\nmodule wrong_first;endmodule\n`elsif SECOND_CHOICE\n`ifndef NEVER_DEFINED\nmodule correct;wire bad__;endmodule\n`endif\n`else\nmodule wrong_last;endmodule\n`endif\n");
    check(linted.structure.size()==1&&linted.structure.front().name=="correct"&&count(linted,"GJB10157.5.2.2")==1,
        "included conditional definitions propagate through root elsif and nested ifndef");
    linted=lint("`ifdef NEVER_DEFINED\n`include \"flags.vh\"\n`endif\n`ifdef FROM_HEADER\nmodule wrong;endmodule\n`else\nmodule correct;endmodule\n`endif\n");
    check(linted.structure.size()==1&&linted.structure.front().name=="correct","inactive includes do not manufacture a macro definition");
    out=run(includeBranch);
    check(out.conditionalDecisions.size()==3&&out.conditionalDecisions[0].physical.file==root&&
        out.conditionalDecisions[0].physical.line==2&&out.conditionalDecisions[0].active&&
        !out.conditionalDecisions[1].active&&out.conditionalDecisions[2].active,
        "native branch observations record post-directive activity at physical root lines");
    const std::string aliased="`line 200 \"logical.sv\" 0\n"+includeBranch;
    out=run(aliased);
    check(out.issues.empty()&&out.conditionalDecisions[0].physical.file==root&&out.conditionalDecisions[0].physical.line==3,
        "line directives do not replace the physical identity used by conditional projection");
    linted=lint(aliased);
    projected=parser::preprocess({root,core::HdlLanguage::SystemVerilog,aliased},{},&out);
    const auto physicalUnits=parser::parseDesignUnits(projected.source);
    check(physicalUnits.size()==1&&physicalUnits.front().location.file==root&&physicalUnits.front().location.line==4&&
        linted.structure.size()==1&&linted.structure.front().location.file=="logical.sv"&&linted.structure.front().location.line==202&&
        std::any_of(linted.violations.begin(),linted.violations.end(),[](const auto& item){
            return item.ruleId=="GJB10157.5.2.2"&&item.file=="logical.sv"&&item.line==202;
        }),"physical adapter projection and expanded model report coordinates remain distinct after line directives");
    out=run("`define ID(x) x\nmodule m;\nwire `ID(\nname\n);\n`ifdef SYNTHESIS\nwire other;\n`endif\nendmodule\n");
    check(out.issues.empty()&&out.conditionalDecisions.size()==2&&out.conditionalDecisions[0].physical.line==6&&
        out.conditionalDecisions[1].physical.line==8,"multiline macro arguments do not shift later physical conditional decisions");
    out=run("`include \"branch_flags.vh\"\n`ifdef SECOND_CHOICE\nmodule m;endmodule\n`endif\n");
    check(out.issues.empty()&&out.conditionalDecisions.size()==4&&out.conditionalDecisions[0].physical.file==base/"branch_flags.vh"&&
        out.conditionalDecisions[2].physical.file==root&&out.conditionalDecisions[2].physical.line==2,
        "include decisions and parent decisions retain separate file-stack identities");
    linted=lint("`include \"flags.vh\"\n`ifdef FROM_HEADER\nmodule logical_owner(input [3:0] a,b,output reg y);always @* y=a&&b;endmodule\n`else\nmodule logical_owner(input a,b,output reg y);always @* y=a&&b;endmodule\n`endif\n");
    check(count(linted,"GJB10157.8.8")==1,"project vector-logical helper consumes the same include-selected input as core structure");
    topOptions.topModule="macro_owner";
    linted=analysis::Analyzer(topOptions).analyzeSource({root,core::HdlLanguage::SystemVerilog,
        "`define MAKE module macro_owner;wire bad__;endmodule\n`MAKE\n"});
    check(linted.errors.empty()&&count(linted,"GJB10157.5.2.2")==1,
        "top admission uses the expanded owner index for a macro-created root");
    linted=analysis::Analyzer(topOptions).analyzeSource({root,core::HdlLanguage::SystemVerilog,
        "`define MAKE module macro_owner;wire bad__;endmodule\n`MAKE\n`MAKE\n"});
    check(!linted.errors.empty()&&count(linted,"GJB10157.5.2.2")==0,
        "macro-created duplicate tops retain exact-one admission");
    linted=lint("`define OPEN `ifdef NEVER_DEFINED\n`OPEN\nmodule should_not_appear;wire bad__;endmodule\n`endif\n");
    check(linted.structure.empty()&&count(linted,"PP-FRONTEND-DIRECTIVE")>0,
        "a macro-generated conditional with no unique physical directive binding defers structure instead of selecting a guessed branch");

    // Literal/macro/include metamorphic coverage for the migrated native-shaped adapters.
    const std::vector<std::pair<std::string,std::string>> expandedCases{
        {"GJB10157.8.8","module vec(input [3:0] a,b,output reg y);always @* y=a&&b;endmodule"},
        {"GJB10157.9.1.2","module assign_width(input [3:0] a,output [1:0] y);assign y=a;endmodule"},
        {"GJB10157.9.2.1","module fallback(input a,output reg y);always @* case(a) 1'b0:y=0;endcase endmodule"},
        {"GJB10157.9.2.7","module overlap(input a,output reg y);always @* case(a) 1'b0:y=0;1'b0:y=1;default:y=0;endcase endmodule"},
        {"GJB10157.9.2.3","module item_width(input [3:0] a,output reg y);always @* case(a) 1'b0:y=0;default:y=1;endcase endmodule"}
    };
    for(const auto& [rule,text]:expandedCases) {
        const auto literal=lint(text+"\n");
        const auto macro=lint("`define MAKE "+text+"\n`MAKE\n");
        const auto nested=lint("`define ID(x) x\n`define MAKE "+text+"\n`ID(`MAKE)\n");
        check(count(literal,rule)==1,"literal positive fixture has exactly one target diagnostic");
        check(count(macro,rule)==count(literal,rule),"macro-generated complete module preserves predicate result");
        check(count(nested,rule)==count(literal,rule),"nested function-like macro preserves predicate result");
        for(const auto& violation:macro.violations) if(violation.ruleId==rule)
            check(violation.file==root&&violation.line==2&&violation.column==1,
                "expanded diagnostics map to macro invocation without invented columns");
        {std::ofstream f(base/"rule_input.vh");f<<text<<'\n';}
        const auto included=lint("`include \"rule_input.vh\"\n");
        check(count(included,rule)==1,"included complete module is checked by expanded adapter");
        for(const auto& violation:included.violations) if(violation.ruleId==rule)
            check(violation.file==(base/"rule_input.vh")&&violation.line==1,
                "included diagnostic retains header origin");
        const auto inactive=lint("`ifdef NEVER_DEFINED\n"+text+"\n`endif\n");
        check(count(inactive,rule)==0,"inactive generated-rule input stays excluded");
    }
    const std::vector<std::pair<std::string,std::string>> expandedNegativeCases{
        {"GJB10157.8.8","module scalar(input a,b,output reg y);always @* y=a&&b;endmodule"},
        {"GJB10157.9.1.2","module equal_width(input [3:0] a,output [3:0] y);assign y=a;endmodule"},
        {"GJB10157.9.2.1","module fallback(input a,output reg y);always @* case(a) 1'b0:y=0;default:y=1;endcase endmodule"},
        {"GJB10157.9.2.7","module disjoint(input a,output reg y);always @* case(a) 1'b0:y=0;1'b1:y=1;endcase endmodule"},
        {"GJB10157.9.2.3","module equal_item(input [3:0] a,output reg y);always @* case(a) 4'b0000:y=0;default:y=1;endcase endmodule"}
    };
    for(const auto& [rule,text]:expandedNegativeCases) {
        check(count(lint(text+"\n"),rule)==0,"literal negative fixture has no target diagnostic");
        check(count(lint("`define MAKE "+text+"\n`MAKE\n"),rule)==0,
            "macro-expanded negative fixture stays clear");
    }
    const std::string parameterChild="module child #(parameter P=4)(input [P-1:0] a,b,output reg y);always @* y=a&&b;endmodule\n";
    const std::string caseChild="module child #(parameter P=1)(input [3:0] a,input [P-1:0] b,output reg y);always @* case(a) b:y=0;default:y=1;endcase endmodule\n";
    analysis::AnalysisOptions projectOptions;projectOptions.standardId="GJB10157-2021";
    for(const auto& [rule,child]:std::vector<std::pair<std::string,std::string>>{
            {"GJB10157.8.8",parameterChild},{"GJB10157.9.2.3",caseChild}}) {
        check(count(lint(child),rule)==1,"known default parameter width remains available");
        for(const auto& overrideText:std::vector<std::string>{"#(.P(1))","#(1)"}) {
            const std::string parent="module parent;child "+overrideText+" inst();endmodule";
            check(count(lint(child+parent+"\n"),rule)==0,"literal overrides defer default-dependent width");
            check(count(lint(child+"`define MAKE "+parent+"\n`MAKE\n"),rule)==0,
                "macro parent overrides are included in default-parameter admission");
            const auto cross=analysis::Analyzer(projectOptions).analyzeSources({
                {root,core::HdlLanguage::SystemVerilog,child},
                {base/"parent.sv",core::HdlLanguage::SystemVerilog,"`define MAKE "+parent+"\n`MAKE\n"}});
            check(count(cross,rule)==0,"cross-file expanded overrides defer child defaults");
        }
        const auto incomplete=analysis::Analyzer(projectOptions).analyzeSources({
            {root,core::HdlLanguage::SystemVerilog,child},
            {base/"missing.sv",core::HdlLanguage::SystemVerilog,"`MISSING_MODULE\n"}});
        check(count(incomplete,rule)==0&&count(incomplete,"PP-FRONTEND-DIRECTIVE")>0,
            "failed imported root cannot prove absence of overrides");
    }
    linted=lint("`define MAKE module vec(input [3:0] a,b,output reg y);always @* y=a&&b;endmodule\n`line 73 \"logical.sv\" 0\n`MAKE\n");
    check(std::ranges::any_of(linted.violations,[](const auto& v){return v.ruleId=="GJB10157.8.8"&&v.file=="logical.sv"&&v.line==73&&v.column==1;}),
        "line directive uses logical report origin for expanded rule diagnostics");

    const std::vector<std::pair<std::string,int>> conditionCases{
        {"if(cond) y=1'b1;else y=1'b0;",1},
        {"y=cond?1'b1:1'b0;",1},
        {"if(cond[0]) y=1'b1;else y=1'b0;",0},
        {"if(cond==4'b0000) y=1'b1;else y=1'b0;",0},
        {"if(!cond) y=1'b1;else y=1'b0;",0},
        {"if(cond[2:1]) y=1'b1;else y=1'b0;",1},
        {"if({cond[0],cond[1]}) y=1'b1;else y=1'b0;",1},
        {"if((cond)) y=1'b1;else y=1'b0;",1},
        {"if(unknown_width) y=1'b1;else y=1'b0;",0}
    };
    for(const auto& [body,expected]:conditionCases) {
        const auto text="module condition_owner(input [3:0] cond,output reg y);always @* "+body+"endmodule";
        const auto literal=lint(text+"\n");
        const auto macro=lint("`define MAKE "+text+"\n`MAKE\n");
        const auto nested=lint("`define ID(x) x\n`define MAKE "+text+"\n`ID(`MAKE)\n");
        check(count(literal,"GJB10157.9.2.10")==expected,"condition literal fixture retains bounded predicate");
        check(count(macro,"GJB10157.9.2.10")==expected,"condition macro fixture matches literal behavior");
        check(count(nested,"GJB10157.9.2.10")==expected,"condition nested function macro matches literal behavior");
        {std::ofstream f(base/"condition_input.vh");f<<text<<'\n';}
        const auto included=lint("`include \"condition_input.vh\"\n");
        check(count(included,"GJB10157.9.2.10")==expected,"condition header fixture matches literal behavior");
        for(const auto& v:macro.violations) if(v.ruleId=="GJB10157.9.2.10")
            check(v.file==root&&v.line==2&&v.column==1,"condition diagnostic maps to macro invocation");
        for(const auto& v:included.violations) if(v.ruleId=="GJB10157.9.2.10")
            check(v.file==base/"condition_input.vh"&&v.line==1,"condition diagnostic maps to consumed header");
        check(count(lint("`ifdef NEVER_DEFINED\n"+text+"\n`endif\n"),"GJB10157.9.2.10")==0,
            "inactive condition fixture stays excluded");
    }
    linted=lint("`define MAKE module condline(input [3:0] c,output reg y);always @* if(c)y=1;else y=0;endmodule\n`line 88 \"condition_logical.sv\" 0\n`MAKE\n");
    check(std::ranges::any_of(linted.violations,[](const auto& v){return v.ruleId=="GJB10157.9.2.10"&&v.file=="condition_logical.sv"&&v.line==88&&v.column==1;}),
        "condition diagnostic respects logical line filename and line");
    linted=lint("`define MAKE module unknownparam #(parameter W=4)(input [W-1:0] c,output reg y);always @* if(c)y=1;else y=0;endmodule\n`MAKE\n");
    check(count(linted,"GJB10157.9.2.10")==0,"expanded parameter-dependent condition stays unresolved");
    linted=lint("`define MAKE module broken(input [3:0] c,output reg y);always @* if(c)y=1;else y=0;endmodule\n`MAKE\n`UNDEFINED\n");
    check(count(linted,"GJB10157.9.2.10")==0&&count(linted,"PP-FRONTEND-DIRECTIVE")>0,
        "failed root expansion does not fall back to raw condition diagnostics");

    const std::vector<std::pair<std::string,int>> precedenceCases{
        {"if(!a+b)y=1;else y=0;",1},{"if(!(a+b))y=1;else y=0;",0},
        {"if(a==b|b)y=1;else y=0;",1},{"if(a==(b|b))y=1;else y=0;",0},
        {"y<=b?1'b1:1'b0;",1},{"y<=a<=b?1'b1:1'b0;",0},
        {"y=(a<=b)?1'b1:1'b0;",0},{"if(a<=b)y<=b?1'b1:1'b0;",1},
        {"begin y<=b?1'b1:1'b0;end",1},{"if(a)y=0;else y<=b?1'b1:1'b0;",1},
        {"if({!a,b})y=1;else y=0;",1},{"y<=f(a)?1'b1:1'b0;",0}
    };
    for(const auto& [body,expected]:precedenceCases) {
        const auto text="module precedence_owner(input clk,input a,input [3:0] b,output reg y);always @(posedge clk) "+body+" endmodule";
        const auto actual=count(lint(text+"\n"),"GJB10157.9.2.10");
        if(actual!=expected)std::cerr<<"condition fixture: "<<body<<" expected "<<expected<<" got "<<actual<<'\n';
        check(actual==expected,"procedural expression precedence and <= context");
        check(count(lint("`define MAKE "+text+"\n`MAKE\n"),"GJB10157.9.2.10")==expected,
            "macro form preserves procedural expression precedence and <= context");
    }
    linted=lint("module combinational(input [3:0] b,output reg y);always @* y<=b?1'b1:1'b0;endmodule\n");
    check(count(linted,"GJB10157.9.2.10")==1,"bare combinational event control establishes nonblocking assignment boundary");
    linted=lint("module combos(input [3:0] b,output reg y);always_comb y<=b?1'b1:1'b0;endmodule\n");
    check(count(linted,"GJB10157.9.2.10")==1,"always_comb establishes nonblocking assignment boundary");

    const std::string widthChild="module width_child(input [3:0] d);endmodule";
    const std::string directionChild="module direction_child(input [3:0] d);endmodule";
    const std::vector<std::tuple<std::string,std::string,std::string,int>> portCases{
        {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] s);width_child u(.d(s));endmodule",1},
        {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] s);width_child u(s);endmodule",1},
        {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] d);width_child u(.d);endmodule",1},
        {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] s);width_child u(.d({s,s}));endmodule",0},
        {"GJB10157.9.1.1",widthChild,"module parent(input [3:0] s);width_child u(.d(s));endmodule",0},
        {"GJB10157.9.1.1",widthChild,"module parent; width_child u(.d());endmodule",0},
        {"GJB10157.9.1.1",widthChild,"module parent; width_child u(.d(unknown));endmodule",0},
        {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] s);width_child u(.d(s),.d(s));endmodule",0},
        {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] d);width_child u(.*);endmodule",0},
        {"GJB10157.9.1.1","module width_child #(parameter W=4)(input [W-1:0] d);endmodule","module parent(input [1:0] s);width_child #(.W(2)) u(.d(s));endmodule",0},
        {"GJB10157.7.3.3",directionChild,"module parent(inout [3:0] s);direction_child u(.d(s));endmodule",1},
        {"GJB10157.7.3.3",directionChild,"module parent(inout [3:0] s);direction_child u(s);endmodule",1},
        {"GJB10157.7.3.3",directionChild,"module parent(inout [3:0] d);direction_child u(.d);endmodule",1},
        {"GJB10157.7.3.3",directionChild,"module parent(inout [3:0] s);direction_child u(.d({s}));endmodule",0},
        {"GJB10157.7.3.3",directionChild,"module parent(input [3:0] s);direction_child u(.d(s));endmodule",0},
        {"GJB10157.7.3.3","module direction_child(inout [3:0] d);endmodule","module parent(inout [3:0] s);direction_child u(.d(s));endmodule",0},
        { "GJB10157.7.3.3",directionChild,"module parent(inout [3:0] d);direction_child u(.*);endmodule",0},
        {"GJB10157.7.3.3",directionChild,"module parent(inout [3:0] s);direction_child u(.d(s),.*);endmodule",1}
    };
    for(const auto& [rule,child,parent,expected]:portCases) {
        const auto literal=lint(child+"\n"+parent+"\n");
        if(count(literal,rule)!=expected)std::cerr<<"port fixture: "<<rule<<" "<<parent<<'\n';
        check(count(literal,rule)==expected,"literal project binding fixture");
        check(count(lint("`define CHILD "+child+"\n`CHILD\n"+parent+"\n"),rule)==expected,"macro child joins literal parent");
        const auto macroParent=lint(child+"\n`define PARENT "+parent+"\n`PARENT\n");
        check(count(macroParent,rule)==expected,"macro parent joins literal child");
        for(const auto& v:macroParent.violations)if(v.ruleId==rule)
            check(v.file==root&&v.line==3&&v.column==1,"bound diagnostic reports parent macro invocation");
        const auto cross=analysis::Analyzer(projectOptions).analyzeSources({
            {base/"child.sv",core::HdlLanguage::SystemVerilog,"`define CHILD "+child+"\n`CHILD\n"},
            {root,core::HdlLanguage::SystemVerilog,"`define PARENT "+parent+"\n`PARENT\n"}});
        check(count(cross,rule)==expected,"cross-file expanded parent/child binding");
        {std::ofstream f(base/"bound_child.vh");f<<child<<'\n';}
        check(count(lint("`include \"bound_child.vh\"\n"+parent+"\n"),rule)==expected,"included child participates in project binding");
    }
    for(const auto& [rule,child,parent]:std::vector<std::tuple<std::string,std::string,std::string>>{
            {"GJB10157.9.1.1",widthChild,"module parent(input [1:0] s);width_child u(.d(s));endmodule"},
            {"GJB10157.7.3.3",directionChild,"module parent(inout [3:0] s);direction_child u(.d(s));endmodule"}}) {
        check(count(lint(child+"\n"+child+"\n"+parent+"\n"),rule)==0,"duplicate target is not arbitrarily selected");
        check(count(lint(child+"\n"+parent+"\n"+parent+"\n"),rule)==0,"duplicate parent ownership remains unresolved");
        const auto failed=analysis::Analyzer(projectOptions).analyzeSources({
            {root,core::HdlLanguage::SystemVerilog,child+"\n"+parent+"\n"},
            {base/"bad.sv",core::HdlLanguage::SystemVerilog,"`UNDEFINED_MODULE\n"}});
        check(count(failed,rule)==0&&count(failed,"PP-FRONTEND-DIRECTIVE")>0,"unavailable root cannot prove unique project targets");
        const auto samePath=analysis::Analyzer(projectOptions).analyzeSources({
            {root,core::HdlLanguage::SystemVerilog,child+"\n"},
            {root,core::HdlLanguage::SystemVerilog,parent+"\n"}});
        check(count(samePath,rule)==1,"source identity is not collapsed by equal physical path keys");
        const auto includedParent=base/"bound_parent.vh";
        {std::ofstream f(includedParent);f<<parent<<'\n';}
        const auto included=lint(child+"\n`include \"bound_parent.vh\"\n");
        check(count(included,rule)==1,"included parent emits bound diagnostic");
        for(const auto& v:included.violations)if(v.ruleId==rule)
            check(v.file==includedParent&&v.line==1&&v.column==1,"bound diagnostic maps to included parent source");
    }

    const std::string paramA="module alpha #(parameter SHARED=1) ();endmodule";
    const std::string paramZ="module zed #(parameter SHARED=2) ();endmodule";
    auto reused=lint(paramZ+"\n"+paramA+"\n");
    const auto checkReuse=[&](const auto& result,std::size_t expected){
        check(static_cast<std::size_t>(count(result,"GJB10157.5.2.17"))==expected,"parameter reuse multiplicity");
        for(const auto& v:result.violations)if(v.ruleId=="GJB10157.5.2.17")
            check(v.severity==analysis::Severity::Error&&v.column==1&&v.message=="参数SHARED有alpha.SHARED同名",
                "reuse keeps first module reference, native severity and absent column");
    };
    checkReuse(reused,1);
    for(const auto& text:std::vector<std::string>{
            paramZ+"\n`define MAKE "+paramA+"\n`MAKE\n",
            "`define MAKE "+paramZ+"\n`MAKE\n"+paramA+"\n",
            "`define ID(x) x\n`define A "+paramA+"\n`define Z "+paramZ+"\n`ID(`Z)\n`ID(`A)\n"})
        checkReuse(lint(text),1);
    const auto crossReuse=analysis::Analyzer(projectOptions).analyzeSources({
        {base/"z.sv",core::HdlLanguage::SystemVerilog,"`define Z "+paramZ+"\n`Z\n"},
        {base/"a.sv",core::HdlLanguage::SystemVerilog,"`define A "+paramA+"\n`A\n"}});
    checkReuse(crossReuse,1);
    check(std::ranges::any_of(crossReuse.violations,[&](const auto& v){return v.ruleId=="GJB10157.5.2.17"&&v.file==base/"z.sv"&&v.line==2;}),
        "module order chooses later record independently of input order and macro origin");
    {std::ofstream f(base/"reuse_header.vh");f<<paramZ<<'\n';}
    reused=lint(paramA+"\n`include \"reuse_header.vh\"\n");
    checkReuse(reused,1);
    check(std::ranges::any_of(reused.violations,[&](const auto& v){return v.ruleId=="GJB10157.5.2.17"&&v.file==base/"reuse_header.vh"&&v.line==1;}),
        "later parameter reports consumed header source");
    reused=lint("`define MAKE module alpha;parameter SHARED=1,SHARED=2,SHARED=3;endmodule\n`MAKE\n");
    checkReuse(reused,2);
    check(std::ranges::count_if(reused.violations,[&](const auto& v){return v.ruleId=="GJB10157.5.2.17"&&v.file==root&&v.line==2;})==2,
        "same macro invocation line retains later-node report multiplicity");
    check(count(lint("`define MAKE module alpha;localparam SHARED=1;endmodule\n`MAKE\n"+paramZ+"\n"),"GJB10157.5.2.17")==0,
        "expanded localparam is excluded from native parameter selector");
    check(count(lint("`define MAKE module alpha;parameter shared=1;endmodule\n`MAKE\n"+paramZ+"\n"),"GJB10157.5.2.17")==0,
        "parameter-name case remains bytewise distinct");
    check(count(lint("`ifdef NEVER_DEFINED\n"+paramA+"\n`endif\n"+paramZ+"\n"),"GJB10157.5.2.17")==0,
        "inactive duplicate parameters stay excluded");
    reused=lint(paramA+"\n`line 77 \"reuse_logical.sv\" 0\n`define Z "+paramZ+"\n`Z\n");
    checkReuse(reused,1);
    check(std::ranges::any_of(reused.violations,[](const auto& v){return v.ruleId=="GJB10157.5.2.17"&&v.file=="reuse_logical.sv"&&v.line==78&&v.column==1;}),
        "parameter report follows line directive rather than virtual offset");
    const auto failedReuse=analysis::Analyzer(projectOptions).analyzeSources({
        {root,core::HdlLanguage::SystemVerilog,paramA+"\n"+paramZ+"\n"},
        {base/"unknown.sv",core::HdlLanguage::SystemVerilog,"`UNKNOWN_MODULE\n"}});
    check(count(failedReuse,"GJB10157.5.2.17")==0&&count(failedReuse,"PP-FRONTEND-DIRECTIVE")>0,
        "unavailable root cannot establish the first parameter record");
    reused=lint(paramA+"\n"+paramA+"\n"+paramZ+"\n");
    check(count(reused,"GJB10157.5.2.17")==0,"ambiguous module ownership taints that parameter name");
    reused=lint(paramA+"\n"+paramA+"\nmodule beta;parameter INDEPENDENT=1;endmodule\nmodule gamma;parameter INDEPENDENT=2;endmodule\n");
    check(count(reused,"GJB10157.5.2.17")==1&&std::ranges::any_of(reused.violations,[](const auto& v){return v.ruleId=="GJB10157.5.2.17"&&v.message=="参数INDEPENDENT有beta.INDEPENDENT同名";}),
        "unrelated ambiguous parameter names do not suppress independently known duplicates");
    reused=lint("module \\alpha ;parameter \\SHARED =1;endmodule\n"+paramZ+"\n");
    checkReuse(reused,1);
    for(const auto& lifetime:std::vector<std::string>{"automatic","static"}) {
        reused=lint("module "+lifetime+" alpha;parameter SHARED=1;endmodule\n"+paramZ+"\n");
        checkReuse(reused,1);
    }
    const auto samePathReuse=analysis::Analyzer(projectOptions).analyzeSources({
        {root,core::HdlLanguage::SystemVerilog,paramZ+"\n"},
        {root,core::HdlLanguage::SystemVerilog,paramA+"\n"}});
    checkReuse(samePathReuse,1);

    for(const auto& fixture:ClockResetFixtures) {
        const std::string code=fixture.code;
        const auto literal=lint(code+"\n");
        const auto macro=lint("`define WHOLE "+code+"\n`WHOLE\n");
        const auto actualLiteral=count(literal,fixture.clause);
        const auto actualMacro=count(macro,fixture.clause);
        if(actualLiteral!=fixture.count||actualMacro!=fixture.count)
            std::cerr<<"clock/reset fixture "<<fixture.clause<<" expected "<<fixture.count<<" literal "<<actualLiteral<<" macro "<<actualMacro<<'\n';
        check(actualLiteral==fixture.count,"clock/reset literal retains bounded predicate result");
        check(actualMacro==fixture.count,"clock/reset macro uses the same virtual timing and structure model");
        for(const auto& v:macro.violations)if(v.ruleId==fixture.clause)
            check(v.file==root&&v.line==2&&v.column==1&&v.identity.has_value(),
                "clock/reset diagnostics keep distinct identities at invocation origin");
        {std::ofstream file(base/"clock_reset.vh");file<<code<<'\n';}
        check(count(lint("`include \"clock_reset.vh\"\n"),fixture.clause)==fixture.count,
            "clock/reset included design uses consumed source");
        check(count(lint("`ifdef NEVER_DEFINED\n"+code+"\n`endif\n"),fixture.clause)==0,
            "inactive clock/reset designs are excluded");
    }

    analysis::AnalysisOptions clockTopOptions;clockTopOptions.standardId="GJB10157-2021";clockTopOptions.topModule="clock_top";
    for(const auto& secondClock:std::vector<std::string>{"clk_b","clk_a"}) {
        const std::string code="module clock_top(input clk_a,clk_b,d,output reg q0,q1);always @(posedge clk_a)q0<=d;always @(negedge "+secondClock+")q1<=d;endmodule";
        const auto literal=analysis::Analyzer(clockTopOptions).analyzeSource({root,core::HdlLanguage::SystemVerilog,code+"\n"});
        const auto macro=analysis::Analyzer(clockTopOptions).analyzeSource({root,core::HdlLanguage::SystemVerilog,"`define WHOLE "+code+"\n`WHOLE\n"});
        const int expected=secondClock=="clk_a"?0:1;
        check(count(literal,"GJB10157.6.1.7")==expected,"selected top clock-domain relation keeps signal identity across polarities");
        check(count(macro,"GJB10157.6.1.7")==expected,"macro selected top uses matching virtual timing model");
    }

    for(const auto& fixture:SemanticRuleFixtures) {
        const std::string code=fixture.code;
        const auto literal=lint(code+"\n");
        const auto macro=lint("`define WHOLE "+code+"\n`WHOLE\n");
        const auto nested=lint("`define ID(x) x\n`define WHOLE "+code+"\n`ID(`WHOLE)\n");
        if(count(literal,fixture.clause)!=fixture.count||count(macro,fixture.clause)!=fixture.count)
            std::cerr<<"semantic fixture "<<fixture.clause<<" expected "<<fixture.count<<" literal "<<count(literal,fixture.clause)<<" macro "<<count(macro,fixture.clause)<<'\n';
        check(count(literal,fixture.clause)==fixture.count,"semantic literal bounded predicate");
        check(count(macro,fixture.clause)==fixture.count,"semantic whole-macro bounded predicate");
        check(count(nested,fixture.clause)==fixture.count,"semantic nested function-macro bounded predicate");
        for(const auto& v:macro.violations)if(v.ruleId==fixture.clause)
            check(v.file==root&&v.line==2&&v.column==1&&v.identity.has_value(),
                "semantic findings preserve source and event identity");
        {std::ofstream f(base/"semantic_body.vh");f<<code<<'\n';}
        check(count(lint("`include \"semantic_body.vh\"\n"),fixture.clause)==fixture.count,
            "semantic included design uses immutable expanded source");
        check(count(lint("`ifdef NEVER_DEFINED\n"+code+"\n`endif\n"),fixture.clause)==0,
            "inactive semantic design remains excluded");
    }
    const std::string caseOwner="module gate_owner(input s,output reg q);\n";
    const std::string defaultBody="always @* case(s) 1'b0:q=0;default:q=1'bx;endcase\n";
    check(count(lint(caseOwner+defaultBody+"endmodule\n"),"GJB10157.9.2.9")==1,
        "default-X collector admits a CASE on a different native source line");
    {std::ofstream f(base/"case_body.vh");f<<defaultBody;}
    check(count(lint(caseOwner+"`include \"case_body.vh\"\nendmodule\n"),"GJB10157.9.2.9")==0,
        "native CASE/module line-equality gate uses origins, even across files");
    {std::ofstream f(base/"case_body.vh");f<<'\n'<<defaultBody;}
    check(count(lint(caseOwner+"`include \"case_body.vh\"\nendmodule\n"),"GJB10157.9.2.9")==1,
        "distinct included source lines remain eligible for default-X check");
    check(count(lint(caseOwner+"`line 1 \"logical_case.sv\" 0\n"+defaultBody+"endmodule\n"),"GJB10157.9.2.9")==0,
        "native line field obeys line directives rather than virtual parse row");
    for(const auto& expression:std::vector<std::string>{"4'bx001 ** a ** b","(4'bx001 ** a) ** b","4'bx001 ** (a ** b)"}) {
        const int expected=expression=="4'bx001 ** (a ** b)"?1:2;
        const std::string code="module power_owner(input [3:0] a,b,output [3:0] q);assign q="+expression+";endmodule";
        check(count(lint(code+"\n"),"GJB10157.8.5")==expected,"native power grouping preserves each X-bearing arithmetic ancestor");
        check(count(lint("`define WHOLE "+code+"\n`WHOLE\n"),"GJB10157.8.5")==expected,
            "macro power grouping has the same recovered arithmetic ancestry");
    }
    for(const auto& bound:std::vector<std::string>{"0","2","UNKNOWN_BOUND"}) {
        const std::string code="module zero_owner(input clk,output reg q);integer i;always @(posedge clk)for(i=0;i<"+bound+";i=i+1)q<=1;endmodule";
        const int expected=bound=="0"?1:0;
        check(count(lint(code+"\n"),"GJB10157.9.3.4")==expected,"FOR first-test zero requires a resolved integral condition");
        check(count(lint("`define WHOLE "+code+"\n`WHOLE\n"),"GJB10157.9.3.4")==expected,
            "macro FOR first-test keeps unknown bounds unresolved");
    }

    for(const auto& fixture:PortTopFixtures) {
        const std::string code=fixture.code;
        const auto literal=lint(code+"\n");
        const auto macro=lint("`define WHOLE "+code+"\n`WHOLE\n");
        const auto nested=lint("`define ID(x) x\n`define WHOLE "+code+"\n`ID(`WHOLE)\n");
        if(count(literal,fixture.clause)!=fixture.count||count(macro,fixture.clause)!=fixture.count)
            std::cerr<<"port/top fixture "<<fixture.clause<<" expected "<<fixture.count<<" literal "<<count(literal,fixture.clause)<<" macro "<<count(macro,fixture.clause)<<'\n';
        check(count(literal,fixture.clause)==fixture.count,"port/top literal bounded predicate");
        check(count(macro,fixture.clause)==fixture.count,"port/top whole macro uses parsed root");
        check(count(nested,fixture.clause)==fixture.count,"port/top nested macro uses parsed root");
        for(const auto& v:macro.violations)if(v.ruleId==fixture.clause)
            check(v.file==root&&v.line==2&&v.column==1&&v.identity.has_value(),
                "port/top findings retain distinct events at macro origin");
        {std::ofstream f(base/"port_top_body.vh");f<<code<<'\n';}
        const auto included=lint("`include \"port_top_body.vh\"\n");
        check(count(included,fixture.clause)==fixture.count,"port/top included design uses consumed source");
        for(const auto& v:included.violations)if(v.ruleId==fixture.clause)
            check(v.file==base/"port_top_body.vh"&&v.line==1&&v.identity.has_value(),
                "port/top included diagnostics refer to header source");
        check(count(lint("`ifdef NEVER_DEFINED\n"+code+"\n`endif\n"),fixture.clause)==0,
            "inactive port/top designs are excluded");
    }
    const std::string graphTop="module top_scope(input a,b,output y);child_scope u(.a(a),.b(b),.y(y));endmodule";
    const std::string graphChild="module child_scope(input tri a,input b,output y);assign y=a&b;endmodule";
    const std::string graphOrphan="module orphan_scope(input a,b,output y);assign y=a|b;endmodule";
    for(bool macro:{false,true}) {
        const auto form=[&](const std::string& text) {return macro?"`define WHOLE "+text+"\n`WHOLE\n":text+"\n";};
        const std::vector<core::SourceFile> pair{
            {root,core::HdlLanguage::SystemVerilog,form(graphTop)},
            {base/"child.sv",core::HdlLanguage::SystemVerilog,form(graphChild)}};
        analysis::AnalysisOptions options;options.standardId="GJB10157-2021";
        auto graph=analysis::Analyzer(options).analyzeSources(pair);
        check(count(graph,"GJB10157.5.3.2")==0&&count(graph,"GJB10157.5.3.3")==0,
            "global inferred roots exclude a child in a separate expanded file");
        check(count(graph,"GJB10157.5.3.5")==1,"unregistered output uses matching child parsed model");
        for(const auto& selected:std::vector<std::string>{"child_scope","\\child_scope"}) {
            options.topModule=selected;graph=analysis::Analyzer(options).analyzeSources(pair);
            check(graph.errors.empty()&&count(graph,"GJB10157.5.3.2")==1&&count(graph,"GJB10157.5.3.3")==1,
                "explicit selected top preserves native normalized-name semantics");
            for(const auto& v:graph.violations)if(v.ruleId=="GJB10157.5.3.2"||v.ruleId=="GJB10157.5.3.3")
                check(v.file==base/"child.sv"&&v.line==(macro?2:1)&&v.identity.has_value(),
                    "selected child top reports on its own root origin");
        }
        auto triple=pair;triple.emplace_back(base/"orphan.sv",core::HdlLanguage::SystemVerilog,form(graphOrphan));
        options.topModule.reset();graph=analysis::Analyzer(options).analyzeSources(triple);
        check(count(graph,"GJB10157.5.3.3")==1,"disconnected root remains inferred top across full expanded project");
        options.topModule="top_scope";graph=analysis::Analyzer(options).analyzeSources(triple);
        check(count(graph,"GJB10157.5.3.3")==0,"explicit top selection excludes a disconnected graph root");
        options.topModule="missing_scope";graph=analysis::Analyzer(options).analyzeSources(pair);
        check(!graph.errors.empty()&&count(graph,"GJB10157.5.3.2")==0&&count(graph,"GJB10157.5.3.3")==0,
            "missing selected top fails closed before native top rules");
        auto duplicate=pair;duplicate.emplace_back(base/"duplicate.sv",core::HdlLanguage::SystemVerilog,form(graphChild));
        options.topModule="child_scope";graph=analysis::Analyzer(options).analyzeSources(duplicate);
        check(!graph.errors.empty()&&count(graph,"GJB10157.5.3.2")==0,
            "ambiguous expanded selected top cannot establish native top predicate");
        options.topModule.reset();auto unavailable=pair;
        unavailable.emplace_back(base/"unavailable.sv",core::HdlLanguage::SystemVerilog,"`include \"absent.vh\"\n");
        graph=analysis::Analyzer(options).analyzeSources(unavailable);
        check(count(graph,"GJB10157.5.3.2")==0&&count(graph,"GJB10157.5.3.3")==0,
            "unavailable expanded root cannot prove complete inferred-top selection");
    }
    const std::string exprBody="leaf_scope first(.a(~a),.b(a+b),.y(y));leaf_scope second(a,b,y);";
    const std::string exprOwner="module expr_scope(input a,b,output y);\n";
    {std::ofstream f(base/"actuals.vh");f<<exprBody<<'\n';}
    auto actuals=lint(exprOwner+"`include \"actuals.vh\"\nendmodule\n");
    check(count(actuals,"GJB10157.5.3.1")==2&&count(actuals,"GJB10157.5.2.9")==1,
        "included fragment retains each non-admitted actual and each positional cell");
    for(const auto& v:actuals.violations)if(v.ruleId=="GJB10157.5.3.1"||v.ruleId=="GJB10157.5.2.9")
        check(v.file==base/"actuals.vh"&&v.line==1&&v.identity.has_value(),
            "included instance fragment diagnostic uses native actual source origin");
    actuals=lint(exprOwner+"leaf_scope u(.a(a),.b(1'b0),.c(a[0]),.d(),.y(y));\nendmodule\n");
    check(count(actuals,"GJB10157.5.3.1")==0&&count(actuals,"GJB10157.5.2.9")==0,
        "constants identifiers selects and empty named actuals remain admitted");

    analysis::AnalysisOptions partialOptions;partialOptions.standardId="GJB10157-2021";
    const std::string knownActual="module known_actual(input a,output y);leaf_scope u(.a(~a),.y(y));endmodule";
    auto partial=analysis::Analyzer(partialOptions).analyzeSources({
        {root,core::HdlLanguage::SystemVerilog,"`define WHOLE "+knownActual+"\n`WHOLE\n"},
        {base/"missing_root.sv",core::HdlLanguage::SystemVerilog,"`include \"no_such_header.vh\"\n"}});
    check(count(partial,"GJB10157.5.3.1")==1,
        "unavailable independent root does not suppress proven local argument expression");
    const std::string secondActual="module second_actual(input a,output y);leaf_scope u(.a(~a),.y(y));endmodule";
    const auto samePathActuals=analysis::Analyzer(partialOptions).analyzeSources({
        {root,core::HdlLanguage::SystemVerilog,"`define WHOLE "+knownActual+"\n`WHOLE\n"},
        {root,core::HdlLanguage::SystemVerilog,"`define WHOLE "+secondActual+"\n`WHOLE\n"}});
    check(count(samePathActuals,"GJB10157.5.3.1")==2,
        "same-path roots retain separate argument events without cross-root duplication");
    std::vector<std::size_t> actualOrdinals;
    for(const auto& v:samePathActuals.violations)if(v.ruleId=="GJB10157.5.3.1"&&v.identity)
        actualOrdinals.push_back(v.identity->inputOrdinal);
    std::sort(actualOrdinals.begin(),actualOrdinals.end());
    check(actualOrdinals==std::vector<std::size_t>{0,1},
        "parsed root ordinal distinguishes identical display locations across inputs");

    const std::string hierarchyHead="module outer(input a,b,output y);middle u(.a(a),.b(b),.y(y));endmodule\nmodule leaf(input a,output y);assign y=a;endmodule\n";
    const std::string hierarchyOwner="module middle(input a,b,output y);\nleaf u(.a(a),.y());\n";
    const auto hierarchyLint=[&](const std::string& body) {return lint(hierarchyHead+hierarchyOwner+body+"endmodule\n");};
    const std::vector<std::pair<std::string,int>> hierarchyCases{
        {"wire spare; assign y=a&b;\n",0},
        {"wire spare;\nassign y=a&b;\n",1},
        {"assign y=a&b;\n",1},
        {"wire spare; assign y=a&\nb;\n",1},
        {"wire\nspare; assign y=a&b;\n",1},
        {"wire spare = a;\n",0},
        {"wire spare =\na;\n",1},
        {"reg spare = 0;\n",1},
        {"wire logic spare = 0;\n",0},
        {"logic [1:0][1:0] spare; assign y=a&b;\n",0},
        {"byte spare = 0;\n",1},
        {"wire spare [0:1]; assign y=a&b;\n",1},
        {"wire spare; assign {y}=a&b;\n",1},
        {"wire spare; assign y[0]=a&b;\n",0},
        {"wire spare; assign y=a&b, spare=a;\n",0},
        {"wire spare; assign y=a&b,\nspare=a;\n",1},
        {"wire spare; always @* y=a&b;\n",1},
        {"initial begin end\n",1},
        {"initial #5 ;\n",1},
        {"initial y=0;\n",1},
        {"function f;input x;reg spare;f=x;endfunction assign y=a&b;\n",1},
        {"generate begin:g wire spare;end endgenerate assign y=a&b;\n",1},
        {"always @* for(integer i=0;i<1;i=i+1) ; assign y=a&b;\n",1}
    };
    for(const auto& [body,expected]:hierarchyCases) {
        const auto tested=hierarchyLint(body);
        if(count(tested,"GJB10157.5.3.4")!=expected)
            std::cerr<<"hierarchy source-line case expected "<<expected<<" actual "<<count(tested,"GJB10157.5.3.4")<<" body "<<body<<'\n';
        check(count(tested,"GJB10157.5.3.4")==expected,
            "non-top exclusion uses native constructor lines and AST root kind");
    }
    const std::string proceduralMiddle="module middle(input a,b,output reg y);leaf u(.a(a),.y());always @* y=a&b;endmodule";
    const std::string flatHierarchy="module outer(input a,b,output y);middle u(.a(a),.b(b),.y(y));endmodule module leaf(input a,output y);assign y=a;endmodule "+proceduralMiddle;
    auto hierarchyMacro=lint("`define WHOLE "+flatHierarchy+"\n`WHOLE\n");
    check(count(hierarchyMacro,"GJB10157.5.3.4")==1,"macro non-top procedural logic uses complete expanded project");
    for(const auto& v:hierarchyMacro.violations)if(v.ruleId=="GJB10157.5.3.4")
        check(v.file==root&&v.line==2&&v.column==1&&v.identity.has_value(),
            "non-top macro module finding keeps event identity and invocation origin");
    {std::ofstream f(base/"hierarchy_wire.vh");f<<"\n\n\n\n\nwire spare;\n";}
    // Assignment and included declaration both have constructor source line 6.
    check(count(hierarchyLint("`include \"hierarchy_wire.vh\"\nassign y=a&b;\n"),"GJB10157.5.3.4")==0,
        "equal constructor source-line integers exclude even across included files");
    {std::ofstream f(base/"hierarchy_wire.vh");f<<"wire spare;\n";}
    check(count(hierarchyLint("`include \"hierarchy_wire.vh\"\nassign y=a&b;\n"),"GJB10157.5.3.4")==1,
        "included declaration's distinct native line does not exclude assignment");
    for(int assignmentLine:{20,21}) {
        const std::string body="`line 20 \"decl.sv\" 0\nwire spare;\n`line "+std::to_string(assignmentLine)+" \"assign.sv\" 0\nassign y=a&b;\n";
        check(count(hierarchyLint(body),"GJB10157.5.3.4")== (assignmentLine==20?0:1),
            "native constructor comparison obeys logical line origins without file equality");
    }
    analysis::AnalysisOptions hierarchyOptions;hierarchyOptions.standardId="GJB10157-2021";
    const std::vector<core::SourceFile> hierarchyRoots{
        {root,core::HdlLanguage::SystemVerilog,"`define WHOLE module outer(input a,b,output y);middle u(.a(a),.b(b),.y(y));endmodule\n`WHOLE\n"},
        {base/"middle.sv",core::HdlLanguage::SystemVerilog,"`define WHOLE "+proceduralMiddle+"\n`WHOLE\n"},
        {base/"leaf.sv",core::HdlLanguage::SystemVerilog,"module leaf(input a,output y);assign y=a;endmodule\n"}};
    auto splitHierarchy=analysis::Analyzer(hierarchyOptions).analyzeSources(hierarchyRoots);
    check(count(splitHierarchy,"GJB10157.5.3.4")==1,"separate expanded files retain non-top mixed middle module");
    hierarchyOptions.topModule="middle";
    splitHierarchy=analysis::Analyzer(hierarchyOptions).analyzeSources(hierarchyRoots);
    check(count(splitHierarchy,"GJB10157.5.3.4")==0,"configured middle top excludes itself while retaining other roots");

    const std::string continuousMiddle="module middle(input a,b,output y);leaf u(.a(a),.y());assign y=a&b;endmodule";
    const std::string flatContinuous="module outer(input a,b,output y);middle u(.a(a),.b(b),.y(y));endmodule module leaf(input a,output y);assign y=a;endmodule "+continuousMiddle;
    check(count(lint(flatContinuous+"\n"),"GJB10157.5.3.4")==0,
        "same-line module port templates can exclude continuous assignments without matching names");
    check(count(lint("`define WHOLE "+flatContinuous+"\n`WHOLE\n"),"GJB10157.5.3.4")==0,
        "whole macro preserves same-origin constructor-line exclusion");
    check(count(lint(hierarchyHead+"module middle(output y,input a,\nb);leaf u(.a(a),.y());assign y=a&b;endmodule\n"),"GJB10157.5.3.4")==1,
        "inherited ANSI port clones preserve template line rather than later identifier line");
    hierarchyOptions.topModule.reset();auto incompleteHierarchy=hierarchyRoots;
    incompleteHierarchy.emplace_back(base/"missing_hierarchy.sv",core::HdlLanguage::SystemVerilog,"`include \"missing_hierarchy.vh\"\n");
    check(count(analysis::Analyzer(hierarchyOptions).analyzeSources(incompleteHierarchy),"GJB10157.5.3.4")==0,
        "non-top inference does not use incomplete expanded project context");

    const auto defaultOwner=[](int nameLine=10,int keywordLine=10) {
        return "`line "+std::to_string(keywordLine)+" \"module_keyword.sv\" 0\nmodule\n`line "+
            std::to_string(nameLine)+" \"module_name.sv\" 0\ndefault_owner(input s,idx,idx$,output reg [63:0] q);\n";
    };
    const auto defaultCase=[](int closeLine=21,int keywordLine=20,std::string kind="case") {
        return "`line "+std::to_string(keywordLine)+" \"case_keyword.sv\" 0\nalways @* "+kind+
            "(\n`line "+std::to_string(closeLine)+" \"case_close.sv\" 0\ns)\n";
    };
    const std::string defaultBranch="`line 30 \"default_branch.sv\" 0\ndefault:begin\n";
    const std::string defaultEnd="end\nendcase\nendmodule\n";
    const auto defaultValue=[](std::string value,int line=31) {
        return "`line "+std::to_string(line)+" \"x_value.sv\" 0\nq="+value+";\n";
    };
    const auto checkDefault=[&](const std::string& source,int expected,const char* label) {
        const auto tested=lint(source);
        if(count(tested,"GJB10157.9.2.9")!=expected)
            std::cerr<<"A-11-3 expected "<<expected<<" actual "<<count(tested,"GJB10157.9.2.9")<<" label "<<label<<'\n';
        check(count(tested,"GJB10157.9.2.9")==expected,label);
        for(const auto& v:tested.violations)if(v.ruleId=="GJB10157.9.2.9")
            check(v.identity.has_value(),"default-X event retains parsed identity before origin conversion");
        return tested;
    };
    checkDefault("module\nm(input s,output reg q);always @* case(s) default:q=1'bx;endcase endmodule\n",0,
        "split module keyword and name uses module constructor callback line");
    checkDefault(defaultOwner()+defaultCase(10,20)+defaultBranch+defaultValue("1'bx")+defaultEnd,0,
        "CASE close/module constructor equality excludes a case whose keyword has another line");
    checkDefault(defaultOwner()+defaultCase(21,10)+defaultBranch+defaultValue("1'bx")+defaultEnd,1,
        "CASE keyword/module equality does not exclude a differently constructed case");
    checkDefault(defaultOwner(11,10)+defaultCase(11)+defaultBranch+defaultValue("1'bx")+defaultEnd,0,
        "module name line is distinct from its keyword for native CASE equality");
    checkDefault(defaultOwner(11,10)+defaultCase(10)+defaultBranch+defaultValue("1'bx")+defaultEnd,1,
        "CASE close sharing only module keyword line remains eligible");
    for(const auto& value:std::vector<std::string>{"'x","1'bx","8'hxF","8'dx"}) {
        checkDefault(defaultOwner()+defaultCase()+defaultBranch+defaultValue(value,10)+defaultEnd,0,
            "X constant/module constructor equality independently excludes a literal");
        checkDefault(defaultOwner()+defaultCase()+defaultBranch+defaultValue(value)+defaultEnd,1,
            "X constant on another native constructor line remains admitted");
    }
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 10 \"x_value.sv\" 0\nq='x\n`line 31 \"semicolon.sv\" 0\n;\n"+defaultEnd,0,
        "unbased X constructor does not borrow the later semicolon line");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 31 \"x_value.sv\" 0\nq=8'hxF\n`line 10 \"semicolon.sv\" 0\n;\n"+defaultEnd,1,
        "based X constructor does not borrow the later semicolon line");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 10 \"x_value.sv\" 0\nq=('x|\n`line 31 \"second_x.sv\" 0\n'x);\n"+defaultEnd,1,
        "one eligible X constant is sufficient when another is module-line excluded");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 10 \"x_value.sv\" 0\nq=('x|'x);\n"+defaultEnd,0,
        "all module-line X constants leave the assignment excluded");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+defaultValue("'x",10)+defaultValue("'x",31)+defaultEnd,1,
        "separate assignments apply constant exclusion independently");
    auto twoDefaults=checkDefault(defaultOwner()+defaultCase()+defaultBranch+defaultValue("'x",31)+defaultValue("'x",32)+defaultEnd,2,
        "two eligible assignments retain multiplicity at the same default branch origin");
    for(const auto& v:twoDefaults.violations)if(v.ruleId=="GJB10157.9.2.9")
        check(v.file==std::filesystem::path("default_branch.sv")&&v.line==30,
            "default branch constructor origin is retained rather than individual X location");
    for(int line:{10,31}) {
        const std::string assignment="`line "+std::to_string(line)+" \"lhs_x.sv\" 0\nq['x]=0;\n";
        checkDefault(defaultOwner()+defaultCase()+defaultBranch+assignment+defaultEnd,line==10?0:1,
            "LHS X constants use the same constructor-line exclusion as RHS constants");
    }
    for(const auto& pair:std::vector<std::pair<std::string,int>>{
        {"1'bx0",0},{"2'bx0",1},{"4'hx0",0},{"5'hx0",1},{"3'ox0",0},{"4'ox0",1},
        {"'hx0",1},{"4'hxz",0},{"5'hxz",1},{"8'h?",0},{"1'bz",0}})
        checkDefault(defaultOwner()+defaultCase()+defaultBranch+defaultValue(pair.first)+defaultEnd,pair.second,
            "default-X consumer inspects retained encoded bits rather than text alone");
    for(const auto& kind:std::vector<std::string>{"case","casex","casez"})
        checkDefault(defaultOwner()+defaultCase(21,20,kind)+defaultBranch+defaultValue("'x")+defaultEnd,
            kind=="casex"?0:1,"case conversion mode preserves X versus Sa constructor states");
    const std::string innerPlain="case(s) default:q='x;endcase\n";
    const std::string innerWild="casex(s) default:q='x;endcase\n";
    checkDefault(defaultOwner()+defaultCase(21,20,"casex")+defaultBranch+innerPlain+defaultEnd,2,
        "nested plain case X is visible to both inner and outer default assignment walks");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+innerWild+defaultEnd,0,
        "nested casex conversion applies at the literal rather than the outer consumer");
    {std::ofstream f(base/"default_x_value.vh");f<<"q=1'bx;\n";}
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+"`include \"default_x_value.vh\"\n"+defaultEnd,1,
        "included X on a different source-line integer is admitted");
    {std::ofstream f(base/"default_x_value.vh");f<<"\n\n\n\n\n\n\n\n\nq=1'bx;\n";}
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+"`include \"default_x_value.vh\"\n"+defaultEnd,0,
        "included X sharing module constructor line is excluded across files");
    const auto macroX=checkDefault("`define VALUE 'x\nmodule macro_x(input s,output reg q);\nalways @* case(s)\ndefault:q=`VALUE;\nendcase endmodule\n",1,
        "macro constant uses invocation origin for constructor-line exclusion");
    for(const auto& v:macroX.violations)if(v.ruleId=="GJB10157.9.2.9")
        check(v.file==root&&v.line==4,"macro X reports on its owning default branch");

    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 31 \"index.sv\" 0\nq[idx$]=1'bx;\n"+defaultEnd,1,
        "dollar name inside an index does not become the assignment root string");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 31 \"index.sv\" 0\nq$[idx]=1'bx;\n"+defaultEnd,0,
        "dollar name in the actual identifier root remains excluded");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 31 \"index.sv\" 0\n{q[idx$]}=1'bx;\n"+defaultEnd,1,
        "concat root does not inherit a descendant dollar-named index");

    const auto stateDesign=[](std::string body,std::string name="mask_owner") {
        return "module "+name+"(input [63:0] a,input s,clk,output reg [63:0]q);"+body+"endmodule";
    };
    const auto checkStates=[&](const auto& tested,std::string_view clause,int expectedX,int expectedZ,const char* label) {
        int actualX=0,actualZ=0;
        for(const auto& v:tested.violations)if(v.ruleId==clause) {
            actualX+=v.message.find(" X ")!=std::string::npos;
            actualZ+=v.message.find(" Z ")!=std::string::npos;
        }
        if(actualX!=expectedX||actualZ!=expectedZ)
            std::cerr<<"state consumer "<<clause<<" expected X/Z "<<expectedX<<'/'<<expectedZ<<" actual "<<actualX<<'/'<<actualZ<<" label "<<label<<'\n';
        check(actualX==expectedX&&actualZ==expectedZ,label);
    };
    struct LiteralConsumerCase {const char* literal;int x,z;};
    for(const auto& item:std::vector<LiteralConsumerCase>{
        {"1'bx0",0,0},{"2'bx0",1,0},{"1'b0x",1,0},{"4'hx0",0,0},{"5'hx0",1,0},
        {"3'oz0",0,0},{"4'oz0",0,1},{"8'hxz",1,1},{"4'hxz",0,1},{"5'hxz",1,1},
        {"0'bx",0,0},{"'x",1,0},{"'z",0,1},{"'hxz",1,1},{"8'dx",1,0},{"8'dz",0,1},
        {"8'b?",0,0},{"8'h?",0,0},{"8'sHx0",1,0},{"4'sHx0",0,0}}) {
        for(bool relation:{false,true}) {
            const std::string clause=relation?"GJB10157.8.4":"GJB10157.8.5";
            const std::string literal=item.literal;
            const auto code=stateDesign(relation?"always @* if(a<"+literal+")q=a;else q=0;":
                                                "assign q=a+"+literal+";");
            const auto plain=lint(code+"\n");
            checkStates(plain,clause,item.x,item.z,"literal consumer uses retained encoded X/Z bits");
            const auto macro=lint("`define WHOLE "+code+"\n`WHOLE\n");
            checkStates(macro,clause,item.x,item.z,"macro consumer uses same literal constructor states");
            for(const auto& v:macro.violations)if(v.ruleId==clause)
                check(v.file==root&&v.line==2&&v.column==1&&v.identity.has_value(),
                    "state-filtered macro report preserves invocation origin and event identity");
            const auto nested=lint("`define ID(x) x\n`define WHOLE "+code+"\n`ID(`WHOLE)\n");
            checkStates(nested,clause,item.x,item.z,"nested macro retains X/Z decoder state");
            {std::ofstream f(base/"state_constructor.vh");f<<code<<'\n';}
            const auto included=lint("`include \"state_constructor.vh\"\n");
            checkStates(included,clause,item.x,item.z,"included state constructor is consumed by rule");
            for(const auto& v:included.violations)if(v.ruleId==clause)
                check(v.file==base/"state_constructor.vh"&&v.line==1&&v.identity.has_value(),
                    "state-filtered included report keeps header origin");
            checkStates(lint("`ifdef NEVER_DEFINED\n"+code+"\n`endif\n"),clause,0,0,
                "inactive state constructors do not enter rule input");
        }
    }
    for(const auto& kind:std::vector<std::string>{"case","casex","casez"})for(bool relation:{false,true}) {
        const auto code=stateDesign("always @* "+kind+"(s) default:"+
            (relation?std::string("if(a<8'hxz)q=a;else q=0;"):std::string("q=a+8'hxz;"))+"endcase");
        const std::string clause=relation?"GJB10157.8.4":"GJB10157.8.5";
        const int expectedX=kind=="casex"?0:1,expectedZ=kind=="case"?1:0;
        checkStates(lint(code+"\n"),clause,expectedX,expectedZ,"case conversion mode is applied before X/Z consumption");
        checkStates(lint("`define WHOLE "+code+"\n`WHOLE\n"),clause,expectedX,expectedZ,
            "macro case conversion distinguishes X/Z from Sa states");
    }
    checkStates(lint(stateDesign("assign q=a+('x|'x);")+"\n"),"GJB10157.8.5",1,0,
        "arithmetic reports once per selected operator and state despite repeated literals");
    checkStates(lint(stateDesign("always @* if(a<('x|'x))q=a;else q=0;")+"\n"),"GJB10157.8.4",2,0,
        "relation reports each constant-state candidate under the selected operator");
    checkStates(lint(stateDesign("assign q=(a+'x)+1'bz;")+"\n"),"GJB10157.8.5",2,1,
        "arithmetic ancestors retain independent state multiplicity");
    checkStates(lint(stateDesign("assign q=(a+1'bx0)*1'bz;")+"\n"),"GJB10157.8.5",0,1,
        "truncated X does not propagate to an arithmetic ancestor that still contains Z");
    checkStates(lint(stateDesign("always @* if((a<'x)>'z)q=a;else q=0;")+"\n"),"GJB10157.8.4",2,1,
        "relation ancestors retain each surviving constant-state pair");
    for(bool relation:{false,true}) {
        const std::string clause=relation?"GJB10157.8.4":"GJB10157.8.5";
        const std::string statement=relation?"if(a<'x)q=a;else q=0;":"q=a+'x;";
        const auto nestedModes=stateDesign("always @* casez(s) default:begin casex(s) default:"+
            statement+"endcase "+statement+"end endcase");
        const auto tested=lint("`define WHOLE "+nestedModes+"\n`WHOLE\n");
        checkStates(tested,clause,1,0,"nested mode pop retains only the outer-case X at a shared macro origin");
        for(const auto& v:tested.violations)if(v.ruleId==clause)
            check(v.file==root&&v.line==2&&v.identity.has_value(),"parsed-offset mask cache does not collapse macro literals");
        const auto innerPlain=stateDesign("always @* casex(s) default:case(s) default:"+statement+"endcase endcase");
        checkStates(lint(innerPlain+"\n"),clause,1,0,"inner plain case literal is not converted by its outer consumer");
    }
    checkStates(lint(stateDesign("always @(posedge clk)q<=a+1'bx0;")+"\n"),"GJB10157.8.4",0,0,
        "nonblocking assignment remains excluded from relation candidates after mask routing");
    checkStates(lint(stateDesign("always @* if(a==='x)q=a;else q=0;")+"\n"),"GJB10157.8.4",0,0,
        "equality remains outside native relational candidate set");
    checkStates(lint(stateDesign("assign q=fn('x,a+1);")+"\n"),"GJB10157.8.5",0,0,
        "state decoder does not borrow a sibling function argument into arithmetic subtree");
    const auto unsupportedState=lint(stateDesign("assign q=a+2147483648'bx;")+"\n");
    const auto unsupportedAssessment=std::find_if(unsupportedState.standardAssessments.begin(),unsupportedState.standardAssessments.end(),
        [](const auto& entry){return entry.clauseId=="GJB10157.8.5";});
    check(unsupportedAssessment!=unsupportedState.standardAssessments.end()&&
        unsupportedAssessment->state==analysis::StandardRuleState::ManualReviewRequired,
        "unsupported literal-width decoder result does not prove rule compliance");
    analysis::AnalysisOptions stateOptions;stateOptions.standardId="GJB10157-2021";
    const auto rootStates=analysis::Analyzer(stateOptions).analyzeSources({
        {root,core::HdlLanguage::SystemVerilog,stateDesign("always @* casex(s) default:q=a+'x;endcase","raw0")+"\n"},
        {root,core::HdlLanguage::SystemVerilog,stateDesign("always @* case (s) default:q=a+'x;endcase","raw1")+"\n"}});
    checkStates(rootStates,"GJB10157.8.5",1,0,"same-path input roots retain independent case conversion caches");
    for(const auto& v:rootStates.violations)if(v.ruleId=="GJB10157.8.5")
        check(v.identity&&v.identity->inputOrdinal==1,"surviving same-path diagnostic retains the correct root ordinal");
    // Pass148: native BASE/BASED_CONSTVAL trivia spans and constructor location.
    for(const auto& literal:std::vector<std::string>{
        "8 'h x","8'h x","'h x","8'h\nx","8 /* size */ 'h /* payload */ x",
        "8 // size\n'h // payload\nx","8'Sh\tx","8'h\r\nx"}) {
        const auto tokens=parser::tokenize({root,core::HdlLanguage::SystemVerilog,"q="+literal+";tail"});
        check(tokens.size()==5&&tokens[2].kind==parser::HdlTokenKind::Number,
            "split based literal is one numeric token without consuming following syntax");
        if(tokens.size()==5) {
            const auto& token=tokens[2];
            const auto newlineCount=std::count(literal.begin(),literal.end(),'\n');
            check(token.offset==2&&token.line==1&&token.column==3&&token.endOffset==2+literal.size()&&
                token.endLine==1+static_cast<std::size_t>(newlineCount),
                "normalized literal retains raw starting coordinates and exclusive raw end span");
            check(tokens[3].text==";"&&tokens[3].offset==token.endOffset&&tokens[4].text=="tail",
                "next syntax begins at the raw span end rather than canonical text length");
        }
        for(bool relation:{false,true}) {
            const auto code=stateDesign(relation?"always @* if(a<"+literal+")q=a;else q=0;":
                                                 "assign q=a+"+literal+";");
            const std::string clause=relation?"GJB10157.8.4":"GJB10157.8.5";
            checkStates(lint(code+"\n"),clause,1,0,"split literal reaches X consumer");
            {std::ofstream f(base/"split_literal.vh");f<<code<<'\n';}
            const auto included=lint("`include \"split_literal.vh\"\n");
            checkStates(included,clause,1,0,"included split literal reaches X consumer");
            for(const auto& v:included.violations)if(v.ruleId==clause)
                check(v.file==base/"split_literal.vh"&&v.identity.has_value(),
                    "split included literal retains consumed input origin and identity");
            checkStates(lint("`ifdef SPLIT_INACTIVE\n"+code+"\n`endif\n"),clause,0,0,
                "inactive split literal does not reach X consumer");
        }
        checkDefault("module split_default(input s,output reg q);\nalways @* case(s)\ndefault:q="+
            literal+";\nendcase endmodule\n",1,"default X accepts a split literal");
    }
    for(const auto& literal:std::vector<std::string>{"1 'b x0","4 /*c*/ 'h x0","8 'h ?"})
        checkStates(lint(stateDesign("assign q=a+"+literal+";")+"\n"),"GJB10157.8.5",0,0,
            "split literal preserves truncation and Sa exclusion");
    checkStates(lint("`define VALUE 8 'h x\n"+stateDesign("assign q=a+`VALUE;")+"\n"),"GJB10157.8.5",1,0,
        "object macro split literal is normalized after expansion");
    checkStates(lint("`define JOIN(w,b,v) w b v\n`define OUT `JOIN(8,'h,x)\n"+
        stateDesign("assign q=a+`OUT;")+"\n"),"GJB10157.8.5",1,0,
        "nested function macro components form one based literal");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 10 \"base.sv\" 0\nq=8'h\n`line 31 \"payload.sv\" 0\nx;\n"+defaultEnd,1,
        "default X compares final payload constructor line rather than size or base start");
    checkDefault(defaultOwner()+defaultCase()+defaultBranch+
        "`line 31 \"base.sv\" 0\nq=8'h\n`line 10 \"payload.sv\" 0\nx;\n"+defaultEnd,0,
        "payload on module constructor line independently excludes split X");
    const auto castTokens=parser::tokenize({root,core::HdlLanguage::SystemVerilog,"8'(a) 1.25 10ns 'x"});
    std::vector<std::string> castNames;for(const auto& t:castTokens)castNames.push_back(t.text);
    check(castNames==std::vector<std::string>{"8'","(","a",")","1.25","10ns","'x"},
        "cast real and time literal fallback remains unchanged");
    const auto vhdlTokens=parser::tokenize({base/"span.vhd",core::HdlLanguage::Vhdl,"a'event 'x' 16#FF#"});
    check(std::none_of(vhdlTokens.begin(),vhdlTokens.end(),[](const auto& t){return t.endOffset!=0;}),
        "Verilog number normalization never consumes VHDL attributes or character literals");
    std::cout<<checks<<" checks, "<<failures<<" failures\n";
    return failures?1:0;
}
