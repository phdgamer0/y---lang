import sys,os,collections,glob
a,b=sys.argv[1:3]
bad=0;tot=0;ia=ib=0
for fa in sorted(glob.glob(a+"/*.asm")):
    fb=os.path.join(b,os.path.basename(fa))
    if not os.path.exists(fb): print("MISSING",fb); bad+=1; continue
    def parts(p):
        s=open(p).read().split("FUNC\n")
        return sorted(s)
    pa,pb=parts(fa),parts(fb)
    tot+=1
    na=sum(x.count("\n") for x in pa); nb=sum(x.count("\n") for x in pb)
    ia+=na; ib+=nb
    if pa!=pb:
        bad+=1; print("DIFF",os.path.basename(fa),na,nb)
print("files",tot,"differing",bad,"instr",ia,ib)
