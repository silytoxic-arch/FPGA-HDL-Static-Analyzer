from pathlib import Path
import struct, json, hashlib
import argparse
cli=argparse.ArgumentParser(description="Replay retained T-Linter lexer/LALR tables offline; never executes the binary")
cli.add_argument("--target",required=True)
cli.add_argument("--output",required=True)
args=cli.parse_args()
p=Path(args.target);d=p.read_bytes();assert hashlib.sha256(d).hexdigest()=="60e6b52875f4d7c3fbdf494d869b3a4bcc3fdc8ee63d8620ea9614da5d6599b0", "Target hash mismatch";pe=struct.unpack_from('<I',d,0x3c)[0];n=struct.unpack_from('<H',d,pe+6)[0];opt=struct.unpack_from('<H',d,pe+20)[0];sections=[]
for i in range(n):
    at=pe+24+opt+i*40;vs,rva,size,off=struct.unpack_from('<IIII',d,at+8);sections.append((rva,size,off))
def offset(va):
    r=va-0x180000000
    return next(off+r-base for base,size,off in sections if base<=r<base+size)
def byte(va):return d[offset(va)]
def short(va):return struct.unpack_from('<h',d,offset(va))[0]
def candidates(word,start=1):
    state=start;history=[start]
    for ch in (word+' ').encode('ascii'):
        cc=byte(0x180e43140+ch)
        for _ in range(128):
            index=short(0x180e43290+state*2)+cc
            if short(0x180e465c0+index*2)==state:break
            state=short(0x180e43a40+state*2)
            if state>0x3b3:cc=byte(0x180e43240+cc)
        else:raise RuntimeError('DFA fallback loop')
        state=short(0x180e441f0+(short(0x180e43290+state*2)+cc)*2);history.append(state)
        if short(0x180e43290+state*2)==0x119e:break
    out=[]
    for end in range(len(history)-1,0,-1):
        state=history[end];lo=short(0x180e429d0+state*2);hi=short(0x180e429d0+(state+1)*2)
        if lo>0 and hi>lo:
            out.append({'length':end,'state':state,'actions':[short(0x180e41900+i*2) for i in range(lo,hi)]})
            break
    return out

rows=[]
for state in [1,13]:
 for word in [" ","\n","x","aF","/*", "//"]:rows.append({'startState':state,'input':word,'accepts':candidates(word,state)})
for row in rows:
    actions=row['accepts'][0]['actions']
    expected={' ':188,'\n':188,'/*':184,'//':190}.get(row['input'])
    if expected is not None:assert expected in actions
    elif row['startState']==13:assert 105 in actions
Path(args.output).write_text(json.dumps({'targetSha256':hashlib.sha256(d).hexdigest(),'boundary':'Offline DFA acceptance-state probes only, no target lexer execution or semantic actions','rows':rows},indent=2)+'\n')
