from pathlib import Path
import struct,json,hashlib,sys
source=Path(sys.argv[1]);d=source.read_bytes();digest=hashlib.sha256(d).hexdigest();assert digest=='60e6b52875f4d7c3fbdf494d869b3a4bcc3fdc8ee63d8620ea9614da5d6599b0'
pe=struct.unpack_from('<I',d,0x3c)[0];count=struct.unpack_from('<H',d,pe+6)[0];optional=struct.unpack_from('<H',d,pe+20)[0];sections=[]
for i in range(count):
 at=pe+24+optional+i*40;_,rva,size,raw=struct.unpack_from('<IIII',d,at+8);sections.append((rva,size,raw))
def offset(va):return next(raw+va-0x180000000-rva for rva,size,raw in sections if rva<=va-0x180000000<rva+size)
rows=[]
for byte,va in [(3,0x180ef3878),(2,0x180ef38a0)]:
 raw=d[offset(va):offset(va)+0x21];rows.append({'consumer':'0x180573c80','constantStateByte':byte,'messageVa':hex(va),'rawHex':raw.hex(),'encoding':'GB18030','message':raw.decode('gb18030')})
Path(sys.argv[2]).write_text(json.dumps({'targetSha256':digest,'boundary':'Static PE bytes linked to retained consumer branches; no target execution','messages':rows},ensure_ascii=False,indent=2)+'\n')
