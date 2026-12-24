/* Host-side replacement of MP28 and Sten skinned primitives.
 * Anchor positions are in bind space, independent of the index order and
 * current animation. Keep the original shaders, transforms and hand draws. */
typedef struct {
    uint32_t nv, ni, levels, offset[12], side[12];
    uint32_t *indices, *pixels;
    float (*vin)[4];
    unsigned char *joint;
    float palette[4][4];
    int bound;
} Mp28Part;
static Mp28Part hd_parts[3][3];

static int mp28_read(FILE *f, Mp28Part *p)
{
    uint32_t hdr[3], pixels=0;
    if (fread(hdr,4,3,f)!=3 || !hdr[0] || hdr[0]>50000 || !hdr[1] ||
        hdr[1]>150000 || hdr[1]%3 || !hdr[2] || hdr[2]>2048 || (hdr[2] & (hdr[2]-1))) return 0;
    p->nv=hdr[0];
    p->ni=hdr[1];
    for (unsigned s=hdr[2];s;s>>=1) {
        p->offset[p->levels]=pixels;
        p->side[p->levels++]=s;
        pixels+=s*s;
    }
    p->vin=calloc(p->nv*5,sizeof *p->vin);
    p->joint=malloc(p->nv);
    p->indices=malloc(p->ni*4);
    p->pixels=malloc(pixels*4);
    if (!p->vin || !p->joint || !p->indices || !p->pixels) return 0;
    for (unsigned j=0;j<p->nv;j++) {
        float in[9], (*v)[4]=p->vin+5*j;
        if (fread(in,4,9,f)!=9 || !(in[8]>=0 && in[8]<=3)) return 0;
        p->joint[j]=(unsigned char)in[8];
        memcpy(v[0],in,12);
        memcpy(v[1],in+3,8);
        v[2][0]=v[2][1]=v[2][2]=0.498f;
        memcpy(v[3],in+5,12);
        for (int k=0;k<4;k++) v[k][3]=1;
    }
    if (fread(p->indices,4,p->ni,f)!=p->ni || fread(p->pixels,4,pixels,f)!=pixels) return 0;
    for (unsigned j=0;j<p->ni;j++) if (p->indices[j]>=p->nv) return 0;
    return 1;
}

static const char *const hd_paths[3]={
    "mods\\recomp\\MP28_HD\\mp28.bin",
    "mods\\recomp\\sten mk2\\sten.bin",
    "mods\\recomp\\Mosin_V4\\weapon.bin"
};
static int mp28_ready(int kind)
{
    static int status[3];
    if (status[kind]) return status[kind]>0;
    status[kind]=-1;
    FILE *f=fopen(hd_paths[kind],"rb");
    if (!f) return 0;
    char magic[8];
    int ok=fread(magic,1,8,f)==8 && !memcmp(magic,kind==2?"MNVPV401":kind?"STENHD01":"MP28HD01",8);
    for (int i=0;ok && i<3;i++) ok=mp28_read(f,&hd_parts[kind][i]);
    fclose(f);
    if (!ok) {
        for (int i=0;i<3;i++) {
            Mp28Part *p=&hd_parts[kind][i];
            free(p->indices); free(p->pixels); free(p->vin); free(p->joint);
            memset(p,0,sizeof *p);
        }
        fprintf(stderr,"[weapon-HD] invalid file, keeping native geometry\n");
        return 0;
    }
    status[kind]=1;
    return 1;
}

static int mp28_draw(const Nv2aGpuState *st,const Nv2aGpuProgram *pg,uint32_t n)
{
    static const float mpAnchors[][3]={
        {-.01825066f,.01196031f,.05718182f}, /* receiver */
        {-.01116310f,.24512818f,.04874859f}, /* magazine */
        {.02930809f,.09285386f,.07088665f},  /* bolt */
        {-.001393965f,.01736302f,.000051769f}, /* trigger */
        {.00436318f,.18485992f,.02118588f},  /* stock */
        {-.00305656f,.20172170f,.0209351f}
    };
    static const float stenAnchors[][3]={
        {.005136111f,.295438498f,.073899522f}, /* receiver */
        {-.077246919f,.286663264f,.047284964f}, /* magazine */
        {-.022923347f,.253159255f,.072199531f}, /* catch */
        {-.005156997f,.237210572f,.069713540f}, /* frame */
        {.041670498f,.082634374f,.069281645f} /* bolt */
    };
    static const float mosinAnchors[][3]={
        {.010455094f,.119530462f,.050193023f},{.044916481f,.118122071f,.009090192f},
        {-.009785307f,.054291554f,.102085494f},{-.020659016f,.090994775f,.060511965f},
        {.002110482f,.864271820f,.057594460f},{.006002327f,.023680419f,.043061238f},
        {.00271749f,.09028387f,.05848974f}
    };
    if (pg->nins!=34 || pg->nused!=5 || !pg->vin || (n<180 && n!=41) || n>520 || !st->tex[0].valid) return 0;
    int part=n==41?0:n==258?1:n==292?2:-1;
    int sten=part<0 && (n<=215 || n>=430);
    if (!sten && n>310) return 0;
    const float (*anchors)[3]=part>=0?mosinAnchors:sten?stenAnchors:mpAnchors;
    for (int k=0;k<5;k++) if (pg->slot[k]!=(unsigned)k) return 0;
    static int installed=-1;
    if (installed<0) {
        installed=0;
        for (int i=0;i<3;i++) {
            FILE *f=fopen(hd_paths[i],"rb");
            if (f) { installed|=1<<i; fclose(f); }
        }
    }
    if (!(installed & (1<<(part>=0?2:sten)))) return 0;
    float bones[4][4]={{0}};
    unsigned found=0;
    for (unsigned i=0;i<n;i++) {
        const float (*v)[4]=pg->vin+i*5;
        for (unsigned k=0;k<(part>=0?7u:sten?5u:6u);k++) {
            if (fabsf(v[0][0]-anchors[k][0])<.000002f &&
                fabsf(v[0][1]-anchors[k][1])<.000002f &&
                fabsf(v[0][2]-anchors[k][2])<.000002f) {
                found |= 1u<<k;
                memcpy(bones[part>=0 ? (k==6) : sten ? (k<3?k:k-3) : (k<4?k:0)],v[4],16);
            }
        }
    }
    if (part>=0 ? found!=(part==2?112u:3u<<(2*part)) : sten ? (found!=7 && found!=24) : (found!=15 && found!=48)) return 0;
    int kind=part>=0?2:sten;
    if (!mp28_ready(kind)) return 0;
    int split=sten?1:2;
    int second=sten?found==24:found==48;
    int start=part>=0?part:second?split:0, end=part>=0?part+1:second?3:split;
    for (int i=start;i<end;i++) {
        Mp28Part *p=&hd_parts[kind][i];
        if (!p->bound || memcmp(bones,p->palette,sizeof bones)) {
            if (!p->bound)
                fprintf(stderr,"[%s-HD] replacing part %d, %u triangles, rows %.0f %.0f %.0f %.0f\n",
                        part>=0?"Mosin V4":sten?"Sten":"MP28",i,p->ni/3,bones[0][0],bones[1][0],bones[2][0],bones[3][0]);
            for (unsigned j=0;j<p->nv;j++) memcpy(p->vin[5*j+4],bones[p->joint[j]],16);
            memcpy(p->palette,bones,sizeof bones);
            p->bound=1;
        }
        Nv2aGpuState state=*st;
        Nv2aGpuProgram prog=*pg;
        Nv2aGpuTexture *tex=&state.tex[0];
        Mp28Part *atlas=part>=0?&hd_parts[2][0]:p;
        tex->slot=part>=0?1049:1043+3*kind+i;
        tex->version=1;
        tex->from_surface=0;
        tex->normalized=1;
        tex->argb=atlas->pixels;
        tex->levels=atlas->levels;
        tex->lv_off=atlas->offset;
        tex->lv_w=tex->lv_h=atlas->side;
        prog.vin=(const float (*)[4])p->vin;
        prog.parallax=0;
        /* The third-person capture tags ordinary batches as hands. Only the
         * identified replacement meshes should use the gun material pass. */
        prog.weapon=1;
        prog.hand=0;
        prog.plx_hash=part>=0 ? 0x4D4E565056340001ULL : sten ? 0x5354454E48440001ULL+i :
                      i<2 ? 0x4D50323848440001ULL+i : 0;
        prog.plx_phash=0;
        nv2a_gpu_draw_program(&state,&prog,p->nv,p->indices,p->ni);
    }
    return 1;
}
