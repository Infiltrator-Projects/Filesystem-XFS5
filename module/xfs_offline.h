/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exclusive offline updates for a clean, single shortform directory and
 * one inode chunk. Reject any allocation not explained by the namespace,
 * the internal log, or the fixed AG metadata. No journal replay. */
enum { X_INODES=64, X_FORK=176, X_EXTENTS=(512-X_FORK)/16,
       X_MAX_RUNS=(FMT_BLOCK-56)/8 };

typedef struct {
    uint32_t first,blocks,gap;
} XMove;
typedef struct {
    uint8_t sb[512],inos[X_INODES][512];
    uint8_t group[FMT_AGS][7][FMT_BLOCK];
    uint32_t first_inode,extended;
    uint64_t live; /* Bit i identifies first_inode + i, independently of directory order. */
    uint32_t count,dir_offset;
    uint8_t used[];
} XEdit;
struct XPlan {
    XEdit *edit;
    XMove move[X_INODES];
    uintptr_t id;
    int state;
};
static uintptr_t x_serial;

static void x_drop(const XfsReader *r,void *p)
{
    if(p)r->host.release(r->host.context,p);
}
static void x_release(const XfsReader *r,struct XPlan *p)
{
    if(p){x_drop(r,p->edit);x_drop(r,p);}
}
static int x_read(const XfsReader *r,uint32_t block,void *out,uint32_t n)
{
    return ifs_fs_host_read_bytes_v2(&r->host,(uint64_t)block*FMT_BLOCK,out,n);
}
static int x_bit(const uint8_t *map,uint32_t pos)
{
    return (map[pos/8]>>(pos%8))&1;
}
static int x_mark(uint8_t *map,uint32_t pos,uint32_t n)
{
    for(uint32_t i=pos;i<pos+n;i++){
        if(x_bit(map,i))return IFS_FS_CORRUPT;
        map[i/8]|=(uint8_t)(1u<<(i%8));
    }
    return IFS_FS_OK;
}
static int x_run(const XfsReader *r,const uint8_t *map,uint32_t n,uint32_t *pos)
{
    uint32_t span=0;
    for(uint32_t i=0;i<r->blocks;i++) {
        if(!(i&32767u) && r->host.cancelled &&
           r->host.cancelled(r->host.context))return IFS_FS_BUSY;
        if(x_bit(map,i))span=0;
        else if(++span==n){*pos=i+1-n;return IFS_FS_OK;}
    }
    return IFS_FS_NO_SPACE;
}
static uint32_t x_phys(const uint8_t *rec)
{
    return (uint32_t)(xfs_be64(rec+8)>>21);
}
static uint32_t x_length(const uint8_t *rec)
{
    return xfs_be32(rec+12)&0x1fffffu;
}
static void x_set(uint8_t *rec,uint32_t logical,uint32_t first,uint32_t blocks)
{
    xfs_put_be64(rec,(uint64_t)logical<<9);
    xfs_put_be64(rec+8,((uint64_t)first<<21)|blocks);
}
static int x_live(const XEdit *x,unsigned slot)
{
    return (int)((x->live>>slot)&1u);
}

/* The fork split is measured in eight-byte units from the end of the
 * inode core. Even an empty attribute fork reserves the tail. */
static unsigned x_extent_limit(const uint8_t *ino)
{
    return ino[82] ? (unsigned)ino[82]/2u : X_EXTENTS;
}
static int x_owners(const XfsReader *r,XEdit *x)
{
    memset(x->used,0,r->blocks/8);
    for(uint32_t a=0;a<FMT_AGS;++a){
        uint32_t log=a==FMT_LOG_AG?FMT_LOG_BLOCKS:0;
        x_mark(x->used,a*r->ag_blocks,(x->extended?13u:8u)+log);
    }
    x_mark(x->used,x->first_inode/8u,8u);
    for(uint32_t i=3;i<X_INODES;++i) {
        if(!x_live(x,i))continue;
        const uint8_t *ino=x->inos[i];
        uint32_t n=xfs_be32(ino+76),pos=0;
        if(n>x_extent_limit(ino) || ino[5]!=2u || (xfs_be16(ino+2)&0170000u)!=0100000u ||
           xfs_be32(ino+16)!=1u || xfs_be16(ino+90) ||
           (xfs_be64(ino+120)&~(x->extended?UINT64_C(8):UINT64_C(0))))
            return IFS_FS_UNSUPPORTED;
        for(uint32_t j=0;j<n;++j){
            const uint8_t *rec=ino+X_FORK+j*16;
            uint32_t start=x_phys(rec),len=x_length(rec);
            if(xfs_be64(rec)!=((uint64_t)pos<<9) || xfs_be64(rec+8)>>53 ||
               !len || start>=r->blocks || len>r->ag_blocks-start%r->ag_blocks ||
               x_mark(x->used,start,len))return IFS_FS_CORRUPT;
            pos+=len;
        }
        const uint64_t bytes=xfs_be64(ino+56);
        if(bytes>r->blocks*FMT_BLOCK || (bytes+FMT_BLOCK-1)/FMT_BLOCK!=pos ||
           xfs_be64(ino+64)!=pos)return IFS_FS_CORRUPT;
    }
    return IFS_FS_OK;
}

/* One-level reverse maps. Ownership comes from the namespace and the
 * fixed metadata layout. No shared extents or deferred frees are allowed.
 * Records are sorted by their physical address within this group. */
static int x_rmap_add(uint8_t *tree,uint32_t start,uint32_t len,uint64_t owner,uint64_t off)
{
    uint32_t n=xfs_be16(tree+6);
    if(n>=(FMT_BLOCK-56u)/24u)return IFS_FS_NO_SPACE;
    uint8_t *at=tree+56u+n*24u;
    while(at>tree+56u && xfs_be32(at-24)>start){
        memcpy(at,at-24,24);
        at-=24;
    }
    xfs_put_be32(at,start);xfs_put_be32(at+4,len);
    xfs_put_be64(at+8,owner);xfs_put_be64(at+16,off);
    xfs_put_be16(tree+6,n+1u);
    return IFS_FS_OK;
}

/* The mkfs profile has FINOBT, RMAPBT, REFLINK and INOBTCNT. Rebuild
 * all three additional roots and require the refcount root to be empty.
 * Only a fully allocated inode chunk is supported (hole mask zero). */
static int x_extended_group(const XfsReader *r,XEdit *x,unsigned a)
{
    uint32_t base=a*r->ag_blocks,log=a==FMT_LOG_AG?FMT_LOG_BLOCKS:0u;
    uint8_t (*g)[FMT_BLOCK]=x->group[a];
    uint8_t *agf=g[0]+512,*agi=g[0]+1024,*fl=g[0]+1536;
    xfs_put_be32(agf+24,5u);xfs_put_be32(agf+36,1u);
    xfs_put_be32(agf+40,1u);xfs_put_be32(agf+44,6u);xfs_put_be32(agf+48,6u);
    xfs_put_be32(agf+80,1u);xfs_put_be32(agf+84,1u);
    xfs_put_be32(agf+88,6u);xfs_put_be32(agf+92,1u);
    xfs_write_crc_le(agf,512,216);
    if(!a)xfs_put_be32(agi+32,x->first_inode);
    xfs_put_be32(agi+328,4u);xfs_put_be32(agi+332,1u);
    xfs_put_be32(agi+336,1u);xfs_put_be32(agi+340,1u);
    xfs_write_crc_le(agi,512,312);
    xfs_put_be32(fl+36,UINT32_MAX);
    for(unsigned j=0;j<6;j++)xfs_put_be32(fl+40+4*j,7u+log+j);
    xfs_write_crc_le(fl,512,32);
    fmt_tree(g[4],"FIB3",a,base+4,r->uuid,!a && x->count<61u);
    if(!a && x->count<61u)memcpy(g[4]+56,g[3]+56,16);
    fmt_tree(g[5],"RMB3",a,base+5,r->uuid,0);
    fmt_tree(g[6],"R3FC",a,base+6,r->uuid,0);
    /* XFS_RMAP_OWN_FS, AG, INOBT, AG, REFC, LOG, AG and INODES.
     * The special owners are stored as unsigned two's-complement values. */
    static const uint8_t fixed[][3]={{0,1,3},{1,2,5},{3,2,6},{5,1,5},{6,1,8}};
    uint8_t *tree=g[5];
    for(unsigned j=0;j<sizeof(fixed)/sizeof(fixed[0]);j++){
        int rc=x_rmap_add(tree,fixed[j][0],fixed[j][1],UINT64_C(0)-fixed[j][2],0);
        if(rc)return rc;
    }
    if(log && x_rmap_add(tree,7,log,UINT64_MAX-3u,0))return IFS_FS_NO_SPACE;
    if(x_rmap_add(tree,7u+log,6,UINT64_MAX-4u,0))return IFS_FS_NO_SPACE;
    if(!a && x_rmap_add(tree,16,8,UINT64_MAX-6u,0))return IFS_FS_NO_SPACE;
    for(unsigned i=3;i<X_INODES;i++){
        if(!x_live(x,i))continue;
        const uint8_t *ino=x->inos[i];
        for(unsigned j=0;j<xfs_be32(ino+76);j++){
            const uint8_t *rec=ino+X_FORK+16u*j;
            uint32_t b=x_phys(rec);
            if(b<base || b-base>=r->ag_blocks)continue;
            int rc=x_rmap_add(tree,b-base,x_length(rec),x->first_inode+i,xfs_be64(rec)>>9);
            if(rc)return rc;
        }
    }
    for(unsigned j=4;j<7;j++)xfs_write_crc_le(g[j],FMT_BLOCK,52);
    return IFS_FS_OK;
}

static unsigned x_group_blocks(const XEdit *x)
{
    return x->extended?7u:4u;
}

static void x_touch(uint8_t *ino,uint64_t ns,int created)
{
    uint64_t stamp;
    if(xfs_be64(ino+120)&8u){
        const uint64_t epoch=UINT64_C(2147483648)*1000000000u;
        if(ns>UINT64_MAX-epoch)return;
        stamp=ns+epoch;
    }else{
        uint64_t sec=ns/1000000000u;
        if(sec>INT32_MAX)return;
        stamp=(sec<<32)|(ns%1000000000u);
    }
    if(created){xfs_put_be64(ino+32,stamp);xfs_put_be64(ino+144,stamp);}
    xfs_put_be64(ino+40,stamp);xfs_put_be64(ino+48,stamp);
}

/* Rebuild both free-space indices from independently decoded file extents.
 * BNO is ordered by block, CNT by length then block. The bounded editor
 * never splits a tree or consumes the AG freelist. */
static int x_groups(const XfsReader *r,XEdit *x)
{
    int rc=x_owners(r,x);
    if(rc)return rc;
    uint64_t total=(x->extended?6u:4u)*FMT_AGS;
    uint32_t available=61u-x->count;
    for(unsigned a=0;a<FMT_AGS;++a) {
        uint32_t base=a*r->ag_blocks;
        uint8_t (*g)[FMT_BLOCK]=x->group[a];
        uint8_t *bno=g[1],*cnt=g[2],*ibt=g[3];
        fmt_tree(bno,"AB3B",a,base+1,r->uuid,0);
        fmt_tree(cnt,"AB3C",a,base+2,r->uuid,0);
        fmt_tree(ibt,"IAB3",a,base+3,r->uuid,a?0:1);
        if(!a){
            xfs_put_be32(ibt+56,x->first_inode);
            xfs_put_be32(ibt+60,(x->extended?0x4000u:0u)|available);
            xfs_put_be64(ibt+64,~x->live);
        }
        uint32_t count=0,n=0,longest=0;
        for(uint32_t i=0;i<r->ag_blocks;) {
            if(x_bit(x->used,base+i)){i++;continue;}
            uint32_t start=i;
            while(i<r->ag_blocks && !x_bit(x->used,base+i))i++;
            uint32_t len=i-start;
            if(n>=X_MAX_RUNS)return IFS_FS_NO_SPACE;
            uint8_t *rec=bno+56+8*n;
            xfs_put_be32(rec,start);xfs_put_be32(rec+4,len);
            uint8_t *at=cnt+56+8*n;
            while(at>cnt+56 && xfs_be32(at-4)>len){
                memcpy(at,at-8,8);at-=8;
            }
            memcpy(at,rec,8);
            n++;count+=len;
            if(len>longest)longest=len;
        }
        total+=count;
        xfs_put_be16(bno+6,n);xfs_put_be16(cnt+6,n);
        for(unsigned i=1;i<4;i++)xfs_write_crc_le(g[i],FMT_BLOCK,52u);
        fmt_ag(g[0],x->sb,r->uuid,a,r->ag_blocks,count);
        uint8_t *agf=g[0]+512,*agi=g[0]+1024;
        xfs_put_be32(agf+56,longest);xfs_write_crc_le(agf,512,216);
        if(!a){xfs_put_be32(agi+28,available);xfs_write_crc_le(agi,512,312);}
        if(x->extended && (rc=x_extended_group(r,x,a)))return rc;
    }
    xfs_put_be64(x->sb+136,available);
    xfs_put_be64(x->sb+144,total);
    xfs_write_crc_le(x->sb,512,224);
    for(unsigned a=0;a<FMT_AGS;++a)memcpy(x->group[a][0],x->sb,512);
    return IFS_FS_OK;
}

/* Keep the formatter's byte-for-byte empty-log check on a fresh volume.
 * Once Linux has appended transactions, require the same validated clean
 * unmount at the head of the journal on every subsequent inventory. No log
 * record is replayed, cleared or written by the offline editor. */
static int x_logged(const XfsReader *r)
{
    return r->clean_lsn > (UINT64_C(1)<<32);
}
static int x_log(const XfsReader *r,int full)
{
    if(x_logged(r)){
        uint64_t lsn=0;
        int rc=xfs_reader_clean_log(r,&lsn);
        if(rc)return rc;
        return lsn==r->clean_lsn?IFS_FS_OK:IFS_FS_BUSY;
    }
    uint8_t expect[FMT_BLOCK],*tmp=r->host.allocate(r->host.context,65536u);
    if(!tmp)return IFS_FS_NO_MEMORY;
    fmt_log(expect,r->uuid);
    uint32_t limit=full?FMT_LOG_BLOCKS:1u;
    int rc=IFS_FS_OK;
    for(uint32_t i=0;i<limit && !rc;i+=16u){
        uint32_t n=full?65536u:FMT_BLOCK;
        rc=x_read(r,(uint32_t)r->log_start+i,tmp,n);
        for(uint32_t j=0;!rc && j<n;j+=FMT_BLOCK) {
            if(memcmp(tmp+j,expect,FMT_BLOCK))rc=IFS_FS_UNSUPPORTED;
            if(!i && !j)memset(expect,0,sizeof(expect));
        }
    }
    x_drop(r,tmp);return rc;
}

/* In a CRC-enabled volume the kernel records a transaction LSN on each
 * object it modifies. Check the original CRC and chronology before
 * comparing it to the independently reconstructed allocation inventory. */
static int x_valid_stamp(const XfsReader *r,uint64_t lsn)
{
    return !lsn || (x_logged(r) && (lsn>>32) && lsn<=r->clean_lsn &&
                    (uint32_t)lsn<(uint64_t)r->log_blocks*(FMT_BLOCK/512));
}
static int x_clean_stamp(const XfsReader *r,uint8_t *p,unsigned len,unsigned off,unsigned crc)
{
    if(le32(p+crc)!=xfs_crc_field(p,len,crc)||!x_valid_stamp(r,xfs_be64(p+off)))
        return IFS_FS_CORRUPT;
    memset(p+off,0,8);
    xfs_write_crc_le(p,len,crc);
    return IFS_FS_OK;
}
/* A mounted kernel updates the primary counters. The secondary copies
 * still describe a previous consistent point. Require all three backups
 * to agree and compare every immutable field to the primary. Its counters
 * are checked separately against the exact live extent and inode census. */
static int x_kernel_group(const XfsReader *r,unsigned ag,unsigned index,
                          uint8_t *p,const uint8_t *expected,uint8_t *replica)
{
    if(index){
        return x_clean_stamp(r,p,FMT_BLOCK,24,52);
    }
    if(x_clean_stamp(r,p+512,512,208,216) ||
       x_clean_stamp(r,p+1024,512,320,312) ||
       x_clean_stamp(r,p+1536,512,24,32))return IFS_FS_CORRUPT;
    if(!x_valid_stamp(r,xfs_be64(p+240)) ||
       le32(p+224)!=xfs_crc_field(p,512,224))return IFS_FS_CORRUPT;
    if(ag){
        /* mkfs leaves pre-allocation superblocks in secondary groups.
         * Only groups 1 and the last one contain the final root number.
         * Match every field, with CRC, before normalising these copies. */
        if(r->rmap && p[126] && !(xfs_be32(expected+216)&0x10u)){
            uint8_t initial[512];
            memcpy(initial,expected,512);
            xfs_put_be64(initial+56,ag==2?UINT64_MAX:r->root);
            xfs_put_be64(initial+64,UINT64_MAX);xfs_put_be64(initial+72,UINT64_MAX);
            xfs_put_be16(initial+100,0xb4a5u);
            initial[126]=1;
            xfs_put_be64(initial+128,0);xfs_put_be64(initial+136,0);
            xfs_put_be64(initial+144,r->blocks-FMT_LOG_BLOCKS-7u*FMT_AGS);
            xfs_put_be64(initial+160,0);xfs_put_be64(initial+168,0);
            xfs_put_be64(initial+232,0);xfs_put_be64(initial+240,0);
            xfs_write_crc_le(initial,512,224);
            if(memcmp(initial,p,512))return IFS_FS_CORRUPT;
            if(ag==2){xfs_put_be64(p+56,r->root);xfs_write_crc_le(p,512,224);}
            if(ag==1)memcpy(replica,p,512);
            else if(memcmp(replica,p,512))return IFS_FS_CORRUPT;
            memcpy(p,expected,512);
            return IFS_FS_OK;
        }
        if(ag==1)memcpy(replica,p,512);
        else if(memcmp(replica,p,512))return IFS_FS_CORRUPT;
        if(xfs_be64(p+136)>61 || xfs_be64(p+144)>r->blocks-FMT_LOG_BLOCKS)
            return IFS_FS_CORRUPT;
        /* On first use of an attribute fork Linux sets ATTRBIT in
         * the primary. A stale copy can lack it, never the reverse. */
        if((xfs_be16(p+100)|0x10u)==xfs_be16(expected+100))
            memcpy(p+100,expected+100,2);
        memcpy(p+136,expected+136,16);
        memcpy(p+240,expected+240,8);
        xfs_write_crc_le(p,512,224);
    }
    return IFS_FS_OK;
}

static int x_scan(const XfsReader *r,XEdit *x,int full)
{
    uint8_t *sb=x->sb;
    int rc=x_read(r,0,sb,512);
    if(rc)return rc;
    x->extended=r->rmap;
    x->first_inode=x->extended?128u:64u;
    /* A NEEDSREPAIR image with reverse mappings requires independent
     * reconciliation of the previous owner tree. Refuse it until then. */
    if(x->extended && (full==2 || !x_logged(r) || !r->sparse ||
       xfs_be32(sb+180)!=8u || xfs_be32(sb+228)!=4u))
        return IFS_FS_UNSUPPORTED;
    if(memcmp(sb,"XFSB",4) || xfs_be32(sb+4)!=FMT_BLOCK || xfs_be64(sb+8)!=r->blocks ||
       xfs_be64(sb+48)!=r->log_start || xfs_be64(sb+56)!=r->root ||
       xfs_be32(sb+84)!=r->ag_blocks || xfs_be32(sb+88)!=FMT_AGS ||
       xfs_be32(sb+96)!=FMT_LOG_BLOCKS || xfs_be16(sb+102)!=FMT_SECTOR ||
       xfs_be16(sb+104)!=512 || xfs_be16(sb+106)!=8 || sb[120]!=12 ||
       sb[121]!=9 || sb[122]!=9 || sb[123]!=3 || sb[124]!=r->ag_log ||
       !r->v5 || r->root!=x->first_inode || r->dir_log || r->inode_bytes!=512 || r->sector_bytes!=512 ||
       r->block_bytes!=FMT_BLOCK || r->ag_blocks*4ull!=r->blocks ||
       r->log_start!=2ull*r->ag_blocks+(x->extended?7u:8u) || r->log_blocks!=FMT_LOG_BLOCKS ||
       (xfs_be16(sb+100)!=0xb4a5u &&
        !(x_logged(r)&&xfs_be16(sb+100)==0xb4b5u)) || sb[126] || xfs_be64(sb+128)!=64 ||
       xfs_be64(sb+64)!=r->root+1 || xfs_be64(sb+72)!=r->root+2 || xfs_be64(sb+16) ||
       xfs_be32(sb+200)!=0x18au || xfs_be32(sb+204)!=0x18au ||
       xfs_be32(sb+208) || xfs_be32(sb+212)!=(x->extended?0xfu:0u) ||
       xfs_be32(sb+216)!=(x->extended?0xbu:full==2?0x11u:1u) || xfs_be32(sb+220) ||
       !x_valid_stamp(r,xfs_be64(sb+240)) || le32(sb+224)!=xfs_crc_field(sb,512,224) ||
       memcmp(sb+32,r->uuid,16))return IFS_FS_UNSUPPORTED;
    if((rc=x_log(r,full)) || (rc=x_read(r,x->first_inode/8u,x->inos,sizeof(x->inos))))return rc;
    const uint8_t *root=x->inos[0],*dir=root+X_FORK;
    uint64_t bytes=xfs_be64(root+56);
    if(root[5]!=1 || (xfs_be16(root+2)&0170000u)!=0040000u ||
       xfs_be32(root+16)!=2 || xfs_be64(root+64) || xfs_be32(root+76) ||
       bytes<6 || bytes>512-X_FORK || dir[1] || xfs_be32(dir+2)!=x->first_inode ||
       dir[0]>61)return IFS_FS_UNSUPPORTED;
    x->count=dir[0];
    x->live=UINT64_C(7); /* root, realtime bitmap and summary */
    x->dir_offset=96;
    uint32_t at=6;
    for(uint32_t i=0;i<x->count;++i) {
        if(at+8>bytes)return IFS_FS_CORRUPT;
        uint32_t len=dir[at];
        unsigned offset=xfs_be16(dir+at+1);
        if(!len || at+8+len>bytes || offset<x->dir_offset || (offset&7u) ||
           dir[at+3+len]!=1 || memchr(dir+at+3,0,len) || memchr(dir+at+3,'/',len))
            return IFS_FS_CORRUPT;
        uint32_t number=xfs_be32(dir+at+4+len);
        if(number<x->first_inode+3u || number>=x->first_inode+X_INODES || x_live(x,number-x->first_inode))
            return IFS_FS_CORRUPT;
        x->live|=UINT64_C(1)<<(number-x->first_inode);
        x->dir_offset=offset;
        const uint8_t *name=dir+at+3;
        if((len==1 && name[0]=='.') || (len==2 && !memcmp(name,"..",2)))
            return IFS_FS_CORRUPT;
        for(uint32_t prev=6;prev<at;prev+=8u+dir[prev])
            if(dir[prev]==len && !memcmp(dir+prev+3,name,len))return IFS_FS_CORRUPT;
        x->dir_offset+=(len+19u)&~7u;
        if(x->dir_offset+8u*(x->count+3u)>FMT_BLOCK)return IFS_FS_CORRUPT;
        at+=8+len;
    }
    if(at!=bytes)return IFS_FS_CORRUPT;
    for(uint32_t i=0;i<X_INODES;i++){
        const uint8_t *ino=x->inos[i];
        if(xfs_be16(ino)!=0x494e || ino[4]!=3 || xfs_be64(ino+152)!=x->first_inode+i ||
           memcmp(ino+160,r->uuid,16) || xfs_be16(ino+80) ||
           (xfs_be64(ino+120)&~(x->extended?UINT64_C(8):UINT64_C(0))) ||
           xfs_be32(ino+96)!=UINT32_MAX ||
           !x_valid_stamp(r,xfs_be64(ino+112)) ||
           le32(ino+100)!=xfs_crc_field(ino,512,100))
            return IFS_FS_CORRUPT;
        /* Linux may leave an empty extent-format attribute fork on
         * ordinary files. Never interpret its bytes as file extents. */
        if(ino[82]){
            unsigned split=8u*ino[82];
            if(!x_logged(r) || !(xfs_be16(sb+100)&0x10u) || i<3 ||
               !x_live(x,i) || ino[83]!=2 || split<16 || split>512-X_FORK-16 ||
               xfs_be32(ino+76)>x_extent_limit(ino))return IFS_FS_UNSUPPORTED;
        }
        if(!x_live(x,i) && (xfs_be16(ino+2) || xfs_be32(ino+16) ||
           xfs_be64(ino+56) || xfs_be64(ino+64) || xfs_be32(ino+76) ||
           xfs_be16(ino+90) || xfs_be64(ino+120)))return IFS_FS_CORRUPT;
        if((i==1 || i==2) && (xfs_be64(ino+56) || xfs_be64(ino+64) ||
           xfs_be32(ino+76)))return IFS_FS_UNSUPPORTED;
    }
    /* Repair is limited to a relocation of the same set of live blocks.
     * The old or new BNO/CNT pair must be internally consistent and agree
     * with the total space in the marked superblock. No log replay here. */
    if(full==2){
        uint64_t ordinary;
        rc=xfs_reader_allocation_summary(r,xfs_be64(sb+144)*FMT_BLOCK,&ordinary);
        if(rc)return rc;
    }
    if((rc=x_groups(r,x)))return rc;
    uint8_t observed[FMT_BLOCK],replica[512]={0};
    for(unsigned a=0;a<FMT_AGS;++a)for(unsigned i=0;i<x_group_blocks(x);++i) {
        if((rc=x_read(r,a*r->ag_blocks+i,observed,FMT_BLOCK)))return rc;
        const uint8_t *expected=x->group[a][i];
        if(x_logged(r)){
            /* A pending repair requires identical marked superblocks. */
            if(full==2 && !i && memcmp(observed,expected,512))return IFS_FS_CORRUPT;
            rc=x_kernel_group(r,a,i,observed,expected,replica);
            if(rc)return rc;
        }
        if(full==2 && i==0){
            /* Match all four marked superblocks, including counters and
             * CRCs. Only the validated free count and longest run can
             * differ in the AGF. AGI, AGFL and inode tree stay identical. */
            if(le32(observed+512+216)!=xfs_crc_field(observed+512,512,216))
                return IFS_FS_CORRUPT;
            memcpy(observed+512+52,expected+512+52,8);
            memcpy(observed+512+216,expected+512+216,4);
        }
        if(full==2 && (i==1 || i==2)){
            uint32_t runs=xfs_be16(observed+6);
            if(runs>X_MAX_RUNS || le32(observed+52)!=xfs_crc_field(observed,FMT_BLOCK,52) ||
               memcmp(observed,expected,6) || memcmp(observed+8,expected+8,44))return IFS_FS_CORRUPT;
            for(unsigned j=56+8*runs;j<FMT_BLOCK;j++)if(observed[j])return IFS_FS_CORRUPT;
            continue;
        }
        if(memcmp(expected,observed,FMT_BLOCK))return IFS_FS_CORRUPT;
    }
    return IFS_FS_OK;
}

static int x_load(const XfsReader *r,XEdit **out,int full)
{
    *out=NULL;
    if(r->blocks<131072u || r->blocks>4194304u || (r->blocks&(r->blocks-1u)) ||
       r->host.volume_bytes!=r->blocks*FMT_BLOCK)return IFS_FS_UNSUPPORTED;
    XEdit *x=r->host.allocate(r->host.context,sizeof(*x)+r->blocks/8);
    if(!x)return IFS_FS_NO_MEMORY;
    memset(x,0,sizeof(*x));
    int rc=x_scan(r,x,full);
    if(!rc)*out=x;
    else x_drop(r,x);
    return rc;
}
static int x_validate(const XfsReader *r,int full)
{
    XEdit *x=NULL;
    int rc=x_load(r,&x,full);
    x_drop(r,x);
    return rc;
}

static int x_find(const XEdit *x,const char *path,uint32_t *index)
{
    if(!path || *path!='/' || !path[1] || strchr(path+1,'/') ||
       !strcmp(path,"/.") || !strcmp(path,"/.."))return IFS_FS_INVALID;
    const uint8_t *dir=x->inos[0]+X_FORK;
    size_t n=strlen(path+1);
    if(n>255u)return IFS_FS_INVALID;
    uint32_t at=6;
    for(unsigned i=0;i<x->count;i++){
        if(n==dir[at] && !memcmp(dir+at+3,path+1,n)){
            *index=xfs_be32(dir+at+4+n)-x->first_inode;
            return IFS_FS_OK;
        }
        at+=8u+dir[at];
    }
    return IFS_FS_NOT_FOUND;
}
static int x_sync(const XfsReader *r)
{
    return r->host.flush(r->host.context)?IFS_FS_IO_ERROR:IFS_FS_OK;
}
static int x_permission(const Mount *m)
{
    if(m->reader->host.capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    return m->fault?IFS_FS_IO_ERROR:IFS_FS_OK;
}

static int x_write_copies(const XfsReader *r,const uint8_t *sb)
{
    for(unsigned a=1;a<FMT_AGS;a++) {
        int rc=fmt_write(&r->host,(uint64_t)a*r->ag_blocks*FMT_BLOCK,sb,512);
        if(rc)return rc;
    }
    return IFS_FS_OK;
}

/* Only an explicit repair on an exclusive, newly mounted recovery handle
 * can republish the two derived free-space indices. The inode census and
 * all four repair markers are re-read before the first write. */
static int x_recover_impl(Mount *m,uint64_t *repaired)
{
    int rc=x_permission(m);
    if(rc)return rc;
    if(m->plan)return IFS_FS_BUSY;
    XfsReader *r=m->reader;
    if(!m->pending)return x_validate(r,1);
    XEdit *x=NULL;
    if((rc=x_load(r,&x,2)))return rc;
    m->fault=1;
    for(unsigned a=0;a<FMT_AGS&&!rc;a++) {
        const uint64_t base=(uint64_t)a*r->ag_blocks*FMT_BLOCK;
        rc=fmt_write(&r->host,base+512,x->group[a][0]+512,512);
        if(!rc)rc=fmt_write(&r->host,base+FMT_BLOCK,x->group[a][1],FMT_BLOCK);
        if(!rc)rc=fmt_write(&r->host,base+2*FMT_BLOCK,x->group[a][2],FMT_BLOCK);
    }
    if(!rc)rc=x_sync(r);
    /* Verify all rebuilt free indices against the inode census before
     * clearing NEEDSREPAIR on any copy. */
    uint8_t actual[FMT_BLOCK],replica[512]={0};
    for(unsigned a=0;a<FMT_AGS&&!rc;a++)for(unsigned i=0;i<4&&!rc;i++){
        rc=x_read(r,a*r->ag_blocks+i,actual,sizeof(actual));
        if(!rc&&x_logged(r)){
            if(!i&&memcmp(actual,x->group[a][i],512))rc=IFS_FS_CORRUPT;
            if(!rc)rc=x_kernel_group(r,a,i,actual,x->group[a][i],replica);
        }
        if(!rc&&memcmp(actual,x->group[a][i],sizeof(actual)))rc=IFS_FS_CORRUPT;
    }
    xfs_put_be32(x->sb+216,1);xfs_write_crc_le(x->sb,512,224);
    if(!rc)rc=x_write_copies(r,x->sb);
    if(!rc)rc=x_sync(r);
    if(!rc)rc=fmt_write(&r->host,0,x->sb,512);
    if(!rc)rc=x_sync(r);
    x_drop(r,x);
    if(!rc)rc=x_validate(r,1);
    if(!rc)rc=xfs_reader_check_root(r);
    if(!rc){m->pending=0;m->fault=0;*repaired=1;}
    return rc;
}
static int x_recover(void *h,uint32_t flags,uint64_t *repaired)
{
    if(flags || !repaired)return IFS_FS_INVALID;
    *repaired=0;
    Mount *m=acquire_mode(h,1);
    return m?finished(m,x_recover_impl(m,repaired)):IFS_FS_INVALID;
}

/* Keep the standard v5 NEEDSREPAIR bit on the primary during metadata
 * publication. Interrupted commits must be repaired offline before reuse.
 * All replacement data has been copied and compared before publication. */
static int x_publish(Mount *m,XEdit *x)
{
    XfsReader *r=m->reader;
    int rc=x_groups(r,x);
    if(rc || (rc=x_sync(r)))return rc;
    for(unsigned i=0;i<X_INODES;i++)xfs_write_crc_le(x->inos[i],512,100);
    uint8_t mark[512];
    memcpy(mark,x->sb,512);
    xfs_put_be32(mark+216,xfs_be32(mark+216)|0x10u);xfs_write_crc_le(mark,512,224);
    m->fault=1;
    /* A relocation changes no volume-wide counters. Mark its secondary
     * copies too. Interrupted namespace mutations remain offline-only. */
    if((rc=fmt_write(&r->host,0,mark,512)) ||
       (m->plan && (rc=x_write_copies(r,mark))) || (rc=x_sync(r)))return rc;
    if((rc=fmt_write(&r->host,(x->first_inode/8u)*FMT_BLOCK,x->inos,sizeof(x->inos))) ||
       (rc=x_sync(r)))return rc;
    for(unsigned a=0;a<FMT_AGS;a++) {
        uint32_t skip=(a&&!m->plan)?0:512;
        uint64_t pos=(uint64_t)a*r->ag_blocks*FMT_BLOCK;
        const uint8_t *g=(const uint8_t *)x->group[a];
        if((rc=fmt_write(&r->host,pos+skip,g+skip,x_group_blocks(x)*FMT_BLOCK-skip)))return rc;
    }
    if((rc=x_sync(r)) || (m->plan && (rc=x_write_copies(r,x->sb))) ||
       (rc=fmt_write(&r->host,0,x->sb,512)) ||
       (rc=x_sync(r)))return rc;
    m->info.free_bytes=(xfs_be64(x->sb+144)-(x->extended?6u:4u)*FMT_AGS)*FMT_BLOCK;
    m->fault=0;
    return IFS_FS_OK;
}

static int x_create_impl(Mount *m,const char *path,uint32_t type)
{
    int rc=x_permission(m);
    if(rc)return rc;
    if(m->plan)return IFS_FS_BUSY;
    if(type!=IFS_FS_ENTRY_FILE)return IFS_FS_UNSUPPORTED;
    const XfsReader *r=m->reader;
    XEdit *x=NULL;
    if((rc=x_load(r,&x,0)))return rc;
    uint32_t id=0;
    rc=x_find(x,path,&id);
    if(!rc)rc=IFS_FS_EXISTS;
    if(rc!=IFS_FS_NOT_FOUND)goto done;
    uint8_t *root=x->inos[0],*dir=root+X_FORK;
    size_t len=strlen(path+1);
    uint32_t at=(uint32_t)xfs_be64(root+56);
    if(at+8+len>512-X_FORK || x->count==61 ||
       x->dir_offset+((len+19u)&~7u)+8u*(x->count+4u)>FMT_BLOCK){
        rc=IFS_FS_NO_SPACE;goto done;
    }
    for(id=3;id<X_INODES && x_live(x,id);++id){}
    if(id==X_INODES){rc=IFS_FS_CORRUPT;goto done;}
    x->live|=UINT64_C(1)<<id;
    ++x->count;
    uint8_t *ino=x->inos[id];
    xfs_put_be16(ino+2,0100644u);xfs_put_be32(ino+16,1u);
    ino[5]=2;ino[83]=2;
    if(x->extended)xfs_put_be64(ino+120,8u);
    if(r->host.realtime_ns || x->extended){
        uint64_t ns=r->host.realtime_ns?r->host.realtime_ns(r->host.context):0;
        x_touch(ino,ns,1);
        if(r->host.realtime_ns)x_touch(root,ns,0);
    }
    dir[0]=(uint8_t)x->count;dir[at]=(uint8_t)len;
    xfs_put_be16(dir+at+1,x->dir_offset);
    memcpy(dir+at+3,path+1,len);
    dir[at+3+len]=1;
    xfs_put_be32(dir+at+4+len,x->first_inode+id);xfs_put_be64(root+56,at+8+len);
    rc=x_publish(m,x);
done:
    x_drop(r,x);return rc;
}

static void x_repoint(uint8_t *ino,uint32_t base,uint32_t len)
{
    memset(ino+X_FORK,0,ino[82]?8u*ino[82]:512u-X_FORK);
    xfs_put_be32(ino+76,1);x_set(ino+X_FORK,0,base,len);
}
static int x_copy(const XfsReader *r,const uint8_t *ino,uint32_t base,uint32_t blocks,
                  uint32_t skip,uint64_t offset,const void *data,uint32_t size)
{
    const uint32_t batch=16u*FMT_BLOCK;
    uint8_t *buf=r->host.allocate(r->host.context,batch*2);
    if(!buf)return IFS_FS_NO_MEMORY;
    int rc=IFS_FS_OK;
    const uint32_t records=xfs_be32(ino+76);
    const uint64_t old_size=xfs_be64(ino+56);
    for(uint32_t i=0;i<blocks;i+=16) {
        uint32_t count=blocks-i>16?16:blocks-i;
        uint32_t n=count*FMT_BLOCK;
        uint64_t pos=(uint64_t)(skip+i)*FMT_BLOCK;
        memset(buf,0,n);
        if(pos<old_size) {
            for(uint32_t j=0;j<records;j++) {
                const uint8_t *rec=ino+X_FORK+j*16;
                uint32_t first=(uint32_t)(xfs_be64(rec)>>9),last=first+x_length(rec);
                uint32_t lo=first>skip+i?first:skip+i;
                uint32_t hi=last<skip+i+count?last:skip+i+count;
                if(hi<=lo)continue;
                rc=x_read(r,x_phys(rec)+(lo-first),buf+(lo-skip-i)*FMT_BLOCK,(hi-lo)*FMT_BLOCK);
                if(rc)goto done;
            }
            if(old_size-pos<n)memset(buf+(old_size-pos),0,n-(old_size-pos));
        }
        if(size && pos<offset+size && pos+n>offset){
            uint64_t lo=pos>offset?pos:offset;
            uint64_t hi=pos+n<offset+size?pos+n:offset+size;
            memcpy(buf+(lo-pos),(const uint8_t *)data+(lo-offset),hi-lo);
        }
        if((rc=fmt_write(&r->host,(uint64_t)(base+i)*FMT_BLOCK,buf,n)) ||
           (rc=x_read(r,base+i,buf+batch,n)))break;
        if(memcmp(buf,buf+batch,n)){rc=IFS_FS_IO_ERROR;break;}
    }
done:
    x_drop(r,buf);return rc;
}
static int x_write_impl(Mount *m,const char *path,uint64_t off,const void *data,uint32_t size)
{
    int rc=x_permission(m);
    if(rc)return rc;
    if(m->plan)return IFS_FS_BUSY;
    if((size && !data) || off>UINT64_MAX-size)return IFS_FS_INVALID;
    const XfsReader *r=m->reader;
    XEdit *x=NULL;
    if((rc=x_load(r,&x,0)))return rc;
    uint32_t idx=0;
    if((rc=x_find(x,path,&idx)) || !size)goto done;
    uint8_t *ino=x->inos[idx];
    uint64_t old=xfs_be64(ino+56);
    if(off>old || off+size>r->host.volume_bytes){rc=IFS_FS_INVALID;goto done;}
    uint64_t end=off+size>old?off+size:old;
    uint32_t total=(uint32_t)((end+FMT_BLOCK-1u)/FMT_BLOCK);
    uint32_t records=xfs_be32(ino+76);
    uint32_t skip=off==old && !(off%FMT_BLOCK) && records<x_extent_limit(ino)?
                  (uint32_t)(off/FMT_BLOCK):0;
    uint32_t need=total-skip,base=0;
    if((rc=x_run(r,x->used,need,&base)) ||
       (rc=x_copy(r,ino,base,need,skip,off,data,size)))goto done;
    if(skip){
        uint8_t *last=ino+X_FORK+(records-1)*16;
        uint32_t first=x_phys(last),n=x_length(last);
        if(first+n==base)x_set(last,skip-n,first,n+need);
        else {
            x_set(last+16,skip,base,need);
            xfs_put_be32(ino+76,records+1);
        }
    }else x_repoint(ino,base,total);
    xfs_put_be64(ino+56,end);xfs_put_be64(ino+64,total);
    if(r->host.realtime_ns)x_touch(ino,r->host.realtime_ns(r->host.context),0);
    rc=x_publish(m,x);
done:
    x_drop(r,x);return rc;
}
static int x_create(void *h,const char *path,uint32_t type)
{
    Mount *m=acquire(h);
    return m?finished(m,x_create_impl(m,path,type)):IFS_FS_INVALID;
}
static int x_write(void *h,const char *path,uint64_t off,const void *data,uint32_t n)
{
    Mount *m=acquire(h);
    return m?finished(m,x_write_impl(m,path,off,data,n)):IFS_FS_INVALID;
}
static int x_check(void *h,uint32_t flags,uint64_t *errors)
{
    if(!errors || flags)return IFS_FS_INVALID;
    *errors=0;
    Mount *m=acquire(h);
    if(!m)return IFS_FS_INVALID;
    int rc=m->fault?IFS_FS_IO_ERROR:x_validate(m->reader,1);
    if(rc==IFS_FS_CORRUPT)*errors=1;
    return finished(m,rc);
}

static int x_free_span(const XfsReader *r,const uint8_t *map,uint32_t at,uint32_t n)
{
    if(at>r->blocks || n>r->blocks-at)return 0;
    for(uint32_t i=0;i<n;i++)if(x_bit(map,at+i))return 0;
    return 1;
}
static int x_plan_impl(Mount *m,const char *path,uint32_t policy,void **out)
{
    if(!path || (policy && policy!=10))return IFS_FS_INVALID;
    if(m->fault)return IFS_FS_IO_ERROR;
    if(m->plan)return IFS_FS_BUSY;
    const XfsReader *r=m->reader;
    XEdit *x=NULL;
    int rc=x_load(r,&x,1);
    if(rc)return rc;
    struct XPlan *p=r->host.allocate(r->host.context,sizeof(*p));
    if(!p){x_drop(r,x);return IFS_FS_NO_MEMORY;}
    memset(p,0,sizeof(*p));p->edit=x;
    uint32_t selected=0;
    if(strcmp(path,"/") && (rc=x_find(x,path,&selected)))goto fail;
    for(unsigned i=3;i<X_INODES;i++) {
        if(!x_live(x,i))continue;
        uint8_t *ino=x->inos[i];
        uint32_t blocks=(uint32_t)xfs_be64(ino+64);
        if(!blocks || (selected && i!=selected))continue;
        uint32_t gap=policy?(blocks+9u)/10u:0u;
        uint32_t after=x_phys(ino+X_FORK)+blocks;
        if(xfs_be32(ino+76)==1 && x_free_span(r,x->used,after,gap)) {
            x_mark(x->used,after,gap);
            p->move[i].gap=gap;
        }else p->move[i]=(XMove){0,blocks,gap};
    }
    for(unsigned i=3;i<X_INODES;i++) {
        if(!x_live(x,i))continue;
        XMove *f=p->move+i;
        if(f->blocks && ((rc=x_run(r,x->used,f->blocks+f->gap,&f->first)) ||
           (rc=x_mark(x->used,f->first,f->blocks+f->gap))))goto fail;
    }
    /* Restore the original allocation snapshot for the stale-plan check. */
    if((rc=x_owners(r,x)))goto fail;
    lock_mounts();
    if(x_serial!=UINTPTR_MAX)p->id=++x_serial;
    unlock_mounts();
    if(!p->id){rc=IFS_FS_BUSY;goto fail;}
    m->plan=p;*out=(void *)p->id;
    return IFS_FS_OK;
fail:
    x_release(r,p);return rc;
}
static int x_plan(void *h,const char *path,uint32_t policy,void **out)
{
    if(!out)return IFS_FS_INVALID;
    *out=NULL;
    Mount *m=acquire(h);
    return m?finished(m,x_plan_impl(m,path,policy,out)):IFS_FS_INVALID;
}
static int x_match(const Mount *m,const void *token)
{
    return m->plan && m->plan->id==(uintptr_t)token;
}
static int x_current(const XfsReader *r,XEdit *expected)
{
    XEdit *x=NULL;
    int rc=x_load(r,&x,1);
    if(!rc && (memcmp(expected->group,x->group,sizeof(x->group)) ||
               memcmp(expected->inos,x->inos,sizeof(x->inos))))rc=IFS_FS_BUSY;
    x_drop(r,x);return rc;
}
static int x_execute_impl(Mount *m,void *token,uint64_t *moved)
{
    if(!x_match(m,token) || m->plan->state)return IFS_FS_INVALID;
    int rc=x_permission(m);
    if(rc)return rc;
    const XfsReader *r=m->reader;
    XEdit *x=m->plan->edit;
    if((rc=x_current(r,x)))return rc;
    uint64_t total=0;
    m->plan->state=-1;
    for(unsigned i=3;i<X_INODES;i++) {
        if(!x_live(x,i))continue;
        XMove f=m->plan->move[i];
        if(!f.blocks)continue;
        uint8_t *ino=x->inos[i];
        if((rc=x_copy(r,ino,f.first,f.blocks,0,0,NULL,0)))return rc;
        x_repoint(ino,f.first,f.blocks);
        total+=xfs_be64(ino+56);
    }
    if(total && (rc=x_publish(m,x)))return rc;
    *moved=total;
    m->plan->state=1;
    return IFS_FS_OK;
}

static int x_execute(void *h,void *token,uint64_t *moved)
{
    if(!moved)return IFS_FS_INVALID;
    *moved=0;
    Mount *m=acquire(h);
    return m?finished(m,x_execute_impl(m,token,moved)):IFS_FS_INVALID;
}
static int x_verify(void *h,void *token)
{
    Mount *m=acquire(h);
    if(!m)return IFS_FS_INVALID;
    if(!x_match(m,token) || m->plan->state!=1)return finished(m,IFS_FS_INVALID);
    XEdit *x=m->plan->edit;
    int rc=x_current(m->reader,x);
    for(unsigned i=3;!rc && i<X_INODES;i++) {
        if(!x_live(x,i))continue;
        XMove f=m->plan->move[i];
        if(!f.first && !f.gap)continue;
        const uint8_t *ino=x->inos[i];
        uint32_t first=x_phys(ino+X_FORK),n=x_length(ino+X_FORK);
        if(xfs_be32(ino+76)!=1 || (f.first && first!=f.first) ||
           !x_free_span(m->reader,x->used,first+n,f.gap))rc=IFS_FS_CORRUPT;
    }
    return finished(m,rc);
}
static void x_free_plan(void *h,void *token)
{
    Mount *m=acquire(h);
    if(m) {
        if(x_match(m,token)){x_release(m->reader,m->plan);m->plan=NULL;}
        (void)finished(m,0);
    }
}

/* Repack directory entries, never the inodes they reference. Removing
 * a name frees only its own slot and advances only its generation. */
static int x_directory_edit(const XfsReader *r,XEdit *x,uint32_t id,const char *to)
{
    uint8_t *root=x->inos[0],*dir=root+X_FORK,temp[512-X_FORK]={0};
    uint32_t src=6,at=6,offset=96;
    memcpy(temp,dir,6);
    for(uint32_t j=0;j<x->count;j++){
        const uint8_t *e=dir+src;src+=8u+e[0];
        uint32_t i=xfs_be32(e+4u+e[0])-x->first_inode;
        if(i==id&&!to)continue;
        uint32_t n=i==id?(uint32_t)strlen(to+1):e[0];
        if(at+8u+n>sizeof(temp))return IFS_FS_NO_SPACE;
        temp[at]=(uint8_t)n;xfs_put_be16(temp+at+1,offset);
        memcpy(temp+at+3,i==id?(const uint8_t *)to+1:e+3,n);
        temp[at+3+n]=1;xfs_put_be32(temp+at+4+n,x->first_inode+i);
        at+=8u+n;offset+=(n+19u)&~7u;
    }
    if(!to){
        --x->count;
        x->live&=~(UINT64_C(1)<<id);
        uint8_t *ino=x->inos[id];
        uint32_t generation=xfs_be32(ino+92);
        memset(ino,0,512);xfs_put_be16(ino,0x494eu);ino[4]=3;ino[5]=2;ino[83]=2;
        xfs_put_be32(ino+92,generation+1u);xfs_put_be32(ino+96,UINT32_MAX);
        xfs_put_be64(ino+152,x->first_inode+id);memcpy(ino+160,r->uuid,16);
        xfs_write_crc_le(ino,512,100);
    }
    temp[0]=(uint8_t)x->count;memcpy(dir,temp,sizeof(temp));xfs_put_be64(root+56,at);
    return IFS_FS_OK;
}
static int x_edit(Mount *m,const char *path,const char *to,uint64_t size,unsigned op)
{
    int rc=x_permission(m);if(rc)return rc;
    if(m->plan)return IFS_FS_BUSY;
    const XfsReader *r=m->reader;
    XEdit *x=NULL;if((rc=x_load(r,&x,0)))return rc;
    uint32_t id=0;if((rc=x_find(x,path,&id)))goto done;
    uint8_t *ino=x->inos[id];
    if(op==IFS_FS_CORE_TRUNCATE){
        if(size>r->host.volume_bytes){rc=IFS_FS_NO_SPACE;goto done;}
        uint64_t old=xfs_be64(ino+56);if(size==old)goto done;
        uint32_t total=(uint32_t)((size+FMT_BLOCK-1u)/FMT_BLOCK);
        if(size>old){
            uint32_t base=0;
            if((rc=x_run(r,x->used,total,&base))||
               (rc=x_copy(r,ino,base,total,0,0,NULL,0)))goto done;
            x_repoint(ino,base,total);
        }else{
            uint32_t used=0,pos=0;
            for(uint32_t j=0;j<xfs_be32(ino+76);j++){
                uint8_t *e=ino+X_FORK+16u*j;
                uint32_t n=x_length(e);if(n>total-pos)n=total-pos;
                if(n){x_set(e,pos,x_phys(e),n);pos+=n;used++;}
                else memset(e,0,16);
            }
            xfs_put_be32(ino+76,used);
        }
        xfs_put_be64(ino+56,size);xfs_put_be64(ino+64,total);
    }else{
        if(op==IFS_FS_CORE_RENAME){
            uint32_t other=0;rc=x_find(x,to,&other);
            if(!rc){rc=other==id?IFS_FS_OK:IFS_FS_EXISTS;goto done;}
            if(rc!=IFS_FS_NOT_FOUND)goto done;
        }
        if((rc=x_directory_edit(r,x,id,to)))goto done;
        ino=x->inos[0];
    }
    if(r->host.realtime_ns)x_touch(ino,r->host.realtime_ns(r->host.context),0);
    rc=x_publish(m,x);
done:
    x_drop(r,x);return rc;
}
static int edit_file(void *h,const char *path,const char *to,uint64_t size,unsigned op)
{
    Mount *m=acquire(h);
    return m?finished(m,x_edit(m,path,to,size,op)):IFS_FS_INVALID;
}

static int remove_regular(void *h,const char *p)
{return edit_file(h,p,NULL,0,IFS_FS_CORE_REMOVE);}
static int rename_regular(void *h,const char *p,const char *to)
{return edit_file(h,p,to,0,IFS_FS_CORE_RENAME);}
static int truncate_regular(void *h,const char *p,uint64_t bytes)
{return edit_file(h,p,NULL,bytes,IFS_FS_CORE_TRUNCATE);}
