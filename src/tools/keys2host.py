#!/usr/bin/env python3
# DSi autorun KEYS script (BTN@start[/step*count]:len,...) -> Mac probe KEYS (frame:BTN:len,...)
import sys
out=[]
for e in sys.argv[1].split(','):
    btn,rest=e.split('@'); when,ln=rest.split(':')
    if '/' in when:
        s,r=when.split('/'); step,cnt=r.split('*'); s,step,cnt=int(s),int(step),int(cnt)
        out+= [f"{s+k*step}:{btn}:{ln}" for k in range(cnt)]
    else: out.append(f"{when}:{btn}:{ln}")
print(','.join(out))
