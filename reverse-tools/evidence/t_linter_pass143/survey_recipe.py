from pathlib import Path
import json,subprocess,collections,sys
base=Path(sys.argv[3]);base.mkdir(exist_ok=True)
audit=json.loads(Path(sys.argv[1]).read_text())
cli=sys.argv[2]
def flatten(code):
    if '`' in code or '\\\n' in code:return None
    result=[];i=0;string=False;escaped=False
    while i<len(code):
        ch=code[i]
        if string:
            if ch in '\r\n':return None
            result.append(ch)
            if escaped:escaped=False
            elif ch=='\\':escaped=True
            elif ch=='"':string=False
            i+=1;continue
        if ch=='"':string=True;result.append(ch);i+=1;continue
        if code.startswith('//',i):
            end=code.find('\n',i+2);i=len(code) if end<0 else end;result.append(' ');continue
        if code.startswith('/*',i):
            end=code.find('*/',i+2)
            if end<0:return None
            i=end+2;result.append(' ');continue
        # Escaped identifiers own all bytes until whitespace, including comment-looking bytes.
        if ch=='\\':
            end=i+1
            while end<len(code) and not code[end].isspace():end+=1
            result.append(code[i:end]);i=end;continue
        result.append(' ' if ch in '\r\n' else ch);i+=1
    return ''.join(result).strip() if not string else None

def probe(path,content,rule):
    path.write_text(content)
    try:
        run=subprocess.run([cli,str(path),'--standard','gjb10157','--format','json'],capture_output=True,text=True,timeout=10)
        data=json.loads(run.stdout)
    except Exception as e:return {'error':str(e)}
    hits=[v for v in data['violations'] if v['ruleId']==rule]
    return {'count':len(hits),'messages':[v['message'] for v in hits],'preprocessorIssues':sum(v['ruleId'].startswith('PP-') for v in data['violations']),'designUnits':data['summary']['designUnits']}
rows=[];skipped=collections.Counter()
for r in audit['rules']:
    if not r['clause'].startswith(('GJB10157.6.','GJB10157.7.','GJB10157.8.','GJB10157.9.')) or r.get('detector_mode')!='Automated':continue
    for index,e in enumerate(r['examples']):
        if e['kind']!='violating':continue
        text=flatten(e['code'])
        if not text:skipped['directives_or_unflattenable']+=1;continue
        case=base/(r['clause']+'-'+str(index));case.mkdir(exist_ok=True)
        path=case/'source.sv'
        literal=probe(path,text+'\n',r['rule_id'])
        if literal.get('count',0)==0 or literal.get('preprocessorIssues',0):skipped['no_flattened_positive_or_pp_issue']+=1;continue
        macroText='`define WHOLE '+text+'\n`WHOLE\n'
        macro=probe(path,macroText,r['rule_id'])
        (case/'literal.txt').write_text(text+'\n');(case/'macro.txt').write_text(macroText)
        row={'clause':r['clause'],'ruleId':r['rule_id'],'example':index,'source':r['source'],'literal':literal,'macro':macro,'sameCount':literal.get('count')==macro.get('count')}
        rows.append(row)
summary={'admittedPairs':len(rows),'sameCount':sum(r['sameCount'] for r in rows),'differentCount':sum(not r['sameCount'] for r in rows),'skipped':dict(skipped)}
out={'version':sys.argv[4],'boundary':'Product candidate survey only: explicit comments removed, source flattened before both forms, preprocessor-bearing examples excluded. Counts may legitimately differ for native source-line predicates; every difference requires static review. Not vendor execution or a conformance oracle.','summary':summary,'rows':rows}
(base/'survey.json').write_text(json.dumps(out,ensure_ascii=False,indent=2)+'\n')
print(json.dumps(summary,ensure_ascii=False))
print(json.dumps([{'rule':r['ruleId'],'clause':r['clause'],'literal':r['literal']['count'],'macro':r['macro'].get('count')} for r in rows if not r['sameCount']],ensure_ascii=False))
