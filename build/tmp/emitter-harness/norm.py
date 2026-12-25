import sys,re
out=[]
def keep(t):
    if t.startswith(".LC"): return " <U>"
    t=re.split(r"[<( \[]",t.replace("void ","").replace("unsigned ",""))[0]
    if not t: return " <U>"
    if re.match(r"^main(\.cold|\.part\.\d+)?$",t): return " <U>"
    if t.startswith(("ys::","std::","__")) or t in ("memcpy","memmove","memset","memcmp","strlen","free","malloc","realloc","calloc","operator","abort","exit","fmod","pow","exp","log","sqrt","floor","ceil","fwrite","fputs","puts","printf","snprintf","pthread_mutex_lock","pthread_mutex_unlock","_Unwind_Resume","bcmp"): return " <"+t+">"
    return " <U>"
for l in sys.stdin:
    l=l.rstrip("\n")
    if not l.strip(): continue
    if re.match(r"^[0-9a-f]+ <.*>:$",l): out.append("FUNC"); continue
    m=re.match(r"^\s*[0-9a-f]+:\t(.*)$",l)
    if not m: continue
    ins=m.group(1)
    if re.match(r'^(data16 )*(cs )*(nop|xchg\s+%ax,%ax)',ins): continue
    ins=re.sub(r"\s*<(.*?)(\+0x[0-9a-f]+)?>\s*$",lambda x:"" if ins.startswith(("call","j")) else keep(x.group(1)),ins)
    ins=re.sub(r"\b0x[0-9a-f]{5,}\b","ADDR",ins)
    ins=re.sub(r"# [0-9a-f]+.*$","# A",ins)
    ins=re.sub(r"^(j\w+|call|jmp)\s+[0-9a-f]+","\\1 A",ins)
    ins=re.sub(r"^(j\w+) A <.*>$",r"\1 A",ins)
    out.append(ins)
print("\n".join(out))
