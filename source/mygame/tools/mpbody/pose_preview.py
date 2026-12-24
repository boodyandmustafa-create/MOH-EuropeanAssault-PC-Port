import numpy as np,struct,math
R=r'C:\moh-port\mygame\mods\recomp'
# body.bin
f=open(R+r'\coopbody\body.bin','rb').read();o=4
nb,nt,ns,rate_i,rows_n=struct.unpack_from('<IIIII',f,o);o+=20
for _ in range(nt):
    _,n,z=struct.unpack_from('<QII',f,o);o+=16
    d=[struct.unpack_from('<II',f,o+8*i) for i in range(n)];o+=8*n+4*sum(a*b for a,b in d)
import re
for _ in range(nb):
    h,vn,nu,gn=struct.unpack_from('<QIII',f,o);o+=20+64
    tx,nins=struct.unpack_from('<II',f,o);o+=8
    o+=nins*16+CONST if False else nins*16+192*16
    o+=vn*nu*16+gn*4
feat=np.frombuffer(f,'<f4',ns*5,o).reshape(ns,5);o+=ns*20
pal=np.frombuffer(f,'<f4',ns*nb*rows_n*4,o).reshape(ns,nb,rows_n,4);o+=ns*nb*rows_n*16
assert f[o:o+4]==b'IDL1',(f[o:o+4],o,len(f))
idle=struct.unpack_from('<III',f,o+4)
BM=[(0,0),(0,4),(0,8),(0,12),(0,16),(0,20),(1,0),(0,24),(0,28),(0,32),(1,4),(0,36),(0,40),(0,44),(0,48),(0,52),(0,60),(0,64),(0,68)]
hold=lambda st:np.array([pal[idle[st],b,r:r+3] for b,r in BM])
# mpanim
g=open(R+r'\fpbody\mpanim.bin','rb').read();nc,_=struct.unpack_from('<II',g,4);o=12;C=[]
for i in range(nc):
    st,di,sp,n,rt=struct.unpack_from('<IIfIf',g,o);o+=20
    C.append([st,di,sp,rt,np.frombuffer(g,'<f4',n*19*12,o).reshape(n,19,3,4).astype(float).copy()]);o+=n*19*48
LEG=list(range(11,19))
def piv(m): return m[:2,2]*.96+m[:2,3]
def rot(m,a,c):
    cs,sn=math.cos(a),math.sin(a);r=np.array([[cs,-sn],[sn,cs]]);m=m.copy()
    t=m[...,:2,3]-c
    m[...,:2,:3]=r@m[...,:2,:3];m[...,:2,3]=t@r.T+c;return m
yaw=lambda m:math.atan2(m[1,0],m[0,0])
for c in C:
    F=c[4]
    ap=-np.mean([yaw(x[0]) for x in F]);al=-np.mean([.5*(yaw(x[11])+yaw(x[15])) for x in F])
    for x in F:
        p=piv(x[0]);x[0]=rot(x[0],ap,p);x[LEG]=rot(x[LEG],al,p)
def upper(x,st):
    h=hold(st);d=np.array([*(piv(x[0])-piv(h[0])),x[0,2,2]*.96+x[0,2,3]-h[0,2,2]*.96-h[0,2,3]])
    y=x.copy();y[1:11]=h[1:11];y[1:11,:,3]+=d;return y
# hib
h=open(R+r'\fpbody\soldier.hib','rb').read()
_,nv,ni,hnt,hnb=struct.unpack_from('<4sIIII',h,0);o=36+8*hnb;TX=[]
for t in range(hnt):
    n,=struct.unpack_from('<I',h,o);o+=4;s=[struct.unpack_from('<II',h,o+8*i) for i in range(n)];o+=8*n
    w,hh=s[0];TX.append(np.frombuffer(h,'u1',w*hh*4,o).reshape(hh,w,4));o+=sum(a*b*4 for a,b in s)
V=np.frombuffer(h,np.dtype([('p','<f4',3),('n','<f4',3),('uv','<f4',2),('w','<f4',3),('b','u1',4)]),nv,o);o+=48*nv
G=[struct.unpack_from('<IIII',h,o+16*i) for i in range(hnt)];o+=16*hnt+ni//3
I=np.frombuffer(h,'<u4',ni,o).astype(int).copy();tt=np.zeros(ni//3,int)
for k,(a,c,v,_) in enumerate(G):I[a:a+c]+=v;tt[a//3:(a+c)//3]=k
T=I.reshape(-1,3)
ph=np.c_[V['p'],np.ones(nv)]
def skin(x):
    P=np.zeros((nv,3))
    for k in range(3):P+=V['w'][:,k:k+1]*np.einsum('nij,nj->ni',x[V['b'][:,k]],ph)
    return P
def render(x,az=0,size=300,el=.25,ppm=140,cz=.9):
    """az 0 = seen from behind (model faces +y)"""
    P=skin(x);ca,sa=math.cos(az),math.sin(az)
    X=ca*P[:,0]+sa*P[:,1];D=-sa*P[:,0]+ca*P[:,1];ce,se=math.cos(el),math.sin(el)
    Z=P[:,2]-cz;Y=ce*Z+se*D;D=ce*D-se*Z
    sx=size/2+X*ppm;sy=size/2-Y*ppm
    img=np.full((size,size,3),90,np.uint8);zb=np.full((size,size),1e9)
    N=np.cross(P[T[:,1]]-P[T[:,0]],P[T[:,2]]-P[T[:,0]]);N/=np.linalg.norm(N,axis=1)[:,None]+1e-12
    sh=.55+.45*np.abs(N@np.array([.3,-.5,.8])/.99)
    uv=V['uv'][T].mean(1)
    for i,t in enumerate(T):
        a,b,c=((sx[q],sy[q]) for q in t)
        x0,x1=max(0,int(min(a[0],b[0],c[0]))),min(size-1,int(max(a[0],b[0],c[0]))+1)
        y0,y1=max(0,int(min(a[1],b[1],c[1]))),min(size-1,int(max(a[1],b[1],c[1]))+1)
        d=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0])
        if abs(d)<1e-6 or x1<x0 or y1<y0:continue
        yy,xx=np.mgrid[y0:y1+1,x0:x1+1]
        u=((xx-a[0])*(c[1]-a[1])-(yy-a[1])*(c[0]-a[0]))/d;v=((b[0]-a[0])*(yy-a[1])-(b[1]-a[1])*(xx-a[0]))/d
        m=(u>=-.02)&(v>=-.02)&(u+v<=1.02);z=D[t[0]]+u*(D[t[1]]-D[t[0]])+v*(D[t[2]]-D[t[0]])
        m&=z<zb[y0:y1+1,x0:x1+1]
        tx=TX[tt[i]];col=tx[int(uv[i,1]%1*tx.shape[0])%tx.shape[0],int(uv[i,0]%1*tx.shape[1])%tx.shape[1],2::-1]
        zb[y0:y1+1,x0:x1+1][m]=z[m];img[y0:y1+1,x0:x1+1][m]=np.clip(col*sh[i]*1.5,0,255)
    return img
if __name__=='__main__':
    from PIL import Image
    d=math.degrees
    for st in (0,1):
        q=hold(st);print('hold',st,'pelvis %.0f spine %.0f head %.0f'%(d(yaw(q[0])),d(yaw(q[1])),d(yaw(q[2]))))
    for c in C:print(c[0],c[1],'%.2f n%d orig-upper spine yaw %.0f'%(c[2],len(c[4]),d(yaw(c[4][0][1]))))
    def old(st,mv,ph):
        ci=[c for c in C if c[0]==st and c[1]==1][-1];x=ci[4][int(ph*len(ci[4]))]
        p=piv(x[0]);y=x.copy();y[[0]+LEG]=rot(x[[0]+LEG],mv,p);return upper(y,st)
    rowsI=[]
    for st in (0,1):
        for mv in (80,-80,0):
            rowsI.append(np.hstack([render(old(st,math.radians(mv),p),a) for p in (0,.25,.5,.75) for a in (0,)]+[render(old(st,math.radians(mv),.25),math.pi)]))
    Image.fromarray(np.vstack(rowsI)).save('old.png')
