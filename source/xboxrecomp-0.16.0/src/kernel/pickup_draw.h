#pragma once
typedef struct {
    float x, y, r, alpha, spin, phase, mode, ax, ay, az, dep;
    /* Camera space centre, projection and world axes. Modes 0/1 are stationary drops, 2 is thrown. */
    float centre[3], th, tv, rot[9], normal[3], heading;
    float box[3];              /* mode 4: rim height over the floor, gun height below the rim, 1 = opened and empty of its lock */
} ArmorDraw;
typedef struct { float x,y,z,u,v,nx,ny,nz; } PickupVertex;
int smoke_pickup_mesh(const PickupVertex **v, const unsigned short **ix, const unsigned char **rgb,
                      int *nv, int *nt, int *w, int *h);
