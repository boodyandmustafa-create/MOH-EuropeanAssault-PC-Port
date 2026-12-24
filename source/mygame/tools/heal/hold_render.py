# the hold pose from the template: python -I hold_render.py out.png ox oy oz size [needle fx fy fz]
import sys, numpy as np
sys.path.insert(0,'.')
import pose_render as pr, hand_preview as h
from PIL import Image
hdr,B=pr.readpose(r'..\..\mods\recomp\heal\hand_pose.txt')
ox,oy,oz,sz=[float(x) for x in sys.argv[2:6]]
N=np.array([0,-0.95,-0.25]); Fd=np.array([-0.95,-0.2,-0.2])
if len(sys.argv)>9: N=np.array([float(x) for x in sys.argv[6:9]]); Fd=np.array([float(x) for x in sys.argv[9:12]])
class A: pass
a=A(); n0=hdr['NEEDLE']*(-1 if sz<0 else 1); a.n0=n0/np.linalg.norm(n0); a.f0=hdr['FOREARM']/np.linalg.norm(hdr['FOREARM'])
R=h.orient(a,N,Fd)
p=hdr['PIVOT']; tgt=np.array([0.064,-0.115,0.619])+np.array([-0.064,-0.015,-0.17])
f=lambda c:(c-p)@R.T+tgt
dr=[(f(cam),m['idx'][ok[m['idx']].all(axis=1)],col) for nv,m,cam,ok,col in pr.cams(B)]
for nv,m,cam,ok,col in pr.cams(B):
    if nv==706:
        rows=(m['vd'][:,4,0]+96.5).astype(int); u,n=np.unique(rows,return_counts=True); prow=u[np.argmax(n)]
        pb=m['vd'][rows==prow,0,:3].mean(axis=0); PM=B[(706,prow)]
c=pb+np.array([ox,oy,oz])
for V,T,col in h.syringe(c,sz): dr.append((f(V@PM[:,:3].T+PM[:,3]),T,col))
print('palm normal',(R@(hdr['PALMN']/np.linalg.norm(hdr['PALMN']))).round(2))
img=h.render(dr,1280,720); img.save(sys.argv[1])
