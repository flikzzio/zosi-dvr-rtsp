# helper: run commands and move small files over the DVR's telnet shell
import socket,time,re,sys,os,base64,hashlib,gzip
class DVR:
    def __init__(s,ip=os.environ.get("DVR_IP","192.168.1.100")):
        s.k=socket.create_connection((ip,23),6); s.k.settimeout(0.3); s.b=bytearray()
        s._until(rb"login: ?$",10); s.k.sendall(b"root\r\n")
        s._until(rb"(?i)password: ?$",10); s.k.sendall(b"\r\n"); s._until(rb"[#$] ?$",10)
        s.n=0; s.k.sendall(b"stty -echo; PS1=; PS2=\n"); time.sleep(0.4); s.run("true")
    def _pump(s):
        try: d=s.k.recv(65536)
        except socket.timeout: return True
        if not d: return False
        if 255 in d:
            o=bytearray();i=0
            while i<len(d):
                if d[i]==255 and i+2<len(d) and d[i+1] in(251,252,253,254):
                    c,op=d[i+1],d[i+2]
                    if c==253: s.k.sendall(bytes([255,252,op]))
                    elif c==251: s.k.sendall(bytes([255,253 if op in(1,3) else 254,op]))
                    i+=3
                else: o.append(d[i]); i+=1
            d=bytes(o)
        s.b+=d; return True
    def _until(s,p,t):
        e=time.time()+t
        while True:
            if re.search(p,bytes(s.b[-300:])): break
            if time.time()>e: raise TimeoutError(bytes(s.b[-300:]))
            if not s._pump(): raise EOFError(bytes(s.b[-300:]))
        r=bytes(s.b); s.b.clear(); return r
    def raw(s,c,t=40):
        s.n+=1; m=f"@@{s.n}@@"
        s.k.sendall(c.encode()+f"\necho; echo '@@'{s.n}'@@'\n".encode())
        r=s._until(m.encode()+rb"\r?\n",t); return r[:r.rfind(m.encode())].rstrip(b"\r\n").lstrip(b"\r\n")
    def run(s,c,t=40): return re.sub(r"\x1b\[[0-9;]*m","",s.raw(c,t).decode("latin1")).replace("\r","")
    def get(s,p,t=60):
        d=gzip.decompress(base64.b64decode(re.sub(rb"\s","".encode(),s.raw(f"gzip -c {p} | base64",t))))
        assert hashlib.md5(d).hexdigest()==s.run(f"md5sum {p}").split()[0],"md5 mismatch"; return d
    def put(s,data,p,mode="755",t=60):
        b=base64.encodebytes(gzip.compress(data,9)).decode()
        s.raw(f"base64 -d <<'EOF_' | gunzip -c > {p}\n{b}EOF_",t)
        assert s.run(f"md5sum {p}").split()[0]==hashlib.md5(data).hexdigest(),"md5 mismatch"; s.run(f"chmod {mode} {p}")
if __name__=="__main__":
    d=DVR()
    for c in sys.argv[1:]: print("$ "+c+"\n"+d.run(c)+"\n")
