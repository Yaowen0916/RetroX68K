#!/usr/bin/env python3
"""Scan fixed host dir, SHA256 manifest, diff vs previous. Read-only.

Superseded by the launcher built-in manifest (saves\\<CODE>\\hostdir-manifest.txt);
kept for manual diffs. See MDX_HOSTDIR.md and tools/hostdir_verify.py."""
import hashlib, json, os, sys
def scan(root):
    out={}
    for dp,_,fs in os.walk(root):
        for f in fs:
            p=os.path.join(dp,f); rel=os.path.relpath(p,root)
            h=hashlib.sha256()
            with open(p,'rb') as fh:
                for c in iter(lambda:fh.read(1<<20),b''): h.update(c)
            out[rel]={'size':os.path.getsize(p),'sha256':h.hexdigest()}
    return out
if __name__=='__main__':
    root,man=sys.argv[1],sys.argv[2]
    cur=scan(root); old=json.load(open(man)) if os.path.exists(man) else {}
    print('added',sorted(set(cur)-set(old))); print('removed',sorted(set(old)-set(cur)))
    print('changed',sorted(k for k in cur.keys()&old.keys() if cur[k]!=old[k]))
    json.dump(cur,open(man,'w'),indent=1)
