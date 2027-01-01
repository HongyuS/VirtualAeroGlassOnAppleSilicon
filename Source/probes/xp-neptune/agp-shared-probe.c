/* Standalone nonlocal-texture transport probe, never installed by Guest Tools.
 * Includes the private transport implementation so static protocol helpers
 * remain private in production. Compile this file alone (not both .c files). */
#include "xpnpt_d3d11.c"

/* Lab only: direct CPU-writable generic SHM -> imported shared D3D11 texture.
 * No XPDM caps changes. Template export supplies real backend linear layout. */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/xp-vbe/vagshaders.h"
#define NPT_CMD_SHARED_OPEN_RES 0x00040001UL
struct _PROBE_OPEN_RES {
    NPT_HDR header;
    ULONGLONG mint;
    ULONG res_id,width,height,mips,array_size,format,samples,usage,bind,cpu_access,misc,pad;
    unsigned char meta[88];
};
typedef char chk_probe_open[(sizeof(struct _PROBE_OPEN_RES)==168)?1:-1];
int main(void)
{
    NPT11_CLIENT c;
    ULONGLONG templ=0,tex=0,srv=0,tex2=0,srv2=0,stg=0,rt=0,rtv=0,vs=0,ps=0,il=0,vb=0,samp=0,rs=0;
    struct {float x,y,z,u,v,r,g,b,a;} quad[4]={{-1,1,.5f,0,0,1,1,1,1},{1,1,.5f,1,0,1,1,1,1},{-1,-1,.5f,0,1,1,1,1,1},{1,-1,.5f,1,1,1,1,1,1}};
    NPT11_INPUT_ELEM elems[3]={{"POSITION",0,NPT11_DXGI_R32G32B32_FLOAT,0,0,0,0},{"TEXCOORD",0,NPT11_DXGI_R32G32_FLOAT,0,12,0,0},{"COLOR",0,NPT11_DXGI_R32G32B32A32_FLOAT,0,20,0,0}};
    NPT11_VIEWPORT vp={0,0,64,64,0,1};NPT11_SAMPLER_DESC sd;
    ULONG fl=0,rid=0,stride=0,off=0,size=0,w=64,h=64,pitch=0,pass=0,frame,x,y;
    XPNPT_BLOB_CREATE_IN ci; XPNPT_BLOB_CREATE_OUT co;
    NPT_REPLY_HDR rep; struct _PROBE_OPEN_RES open;
    unsigned char meta[88],*pixels=NULL; unsigned char *uva=NULL;
    DWORD bytes=0; BOOL ok=FALSE;
    memset(&c,0,sizeof(c));memset(&co,0,sizeof(co));
    if(!npt11_open(&c,"xp-nonlocal-proto",64,64)) {printf("OPEN FAIL %lu\n",GetLastError());return 1;}
    printf("OPEN ABI=%lu hostmem=%lu\n",c.abi_version,c.hostmem_size);
    if(!npt11_create_device(&c,&fl))goto done;printf("DEVICE FL=%lx\n",fl);
    if(!npt11_create_tex2d_misc(&c,w,h,1,NPT11_DXGI_B8G8R8A8_UNORM,NPT11_USAGE_DEFAULT,NPT11_BIND_SHADER_RESOURCE|NPT11_BIND_RENDER_TARGET,0,NPT11_MISC_SHARED|NPT11_MISC_LINEAR_EXPORT,&templ))goto done;
    if(!npt11_export_scanout_blob(&c,templ,&rid,&stride,&off,&size))goto done;
    memcpy(meta,c.read_va,sizeof(meta));printf("TEMPLATE res=%lu stride=%lu off=%lu size=%lu layout=%lu modifier=%I64x\n",rid,stride,off,size,*(ULONG*)(meta+20),*(ULONGLONG*)meta);
    if(stride<w*4||size<stride*h||off>0x400000UL||size>0x400000UL||off+size<off)goto done;
    ci.size=2*((off+size+16383UL)&~16383UL);
    if(!DeviceIoControl(c.dev,IOCTL_XPNPT_BLOB_CREATE,&ci,sizeof(ci),&co,sizeof(co),&bytes,NULL)){printf("BLOB_CREATE FAIL %lu\n",GetLastError());goto done;}
    uva=(unsigned char*)(ULONG_PTR)co.user_va;
    printf("CPU BLOB res=%lu size=%lu va=%p\n",co.res_id,co.size,uva);
    if(!uva||co.size<off+size)goto done;
    memset(&open,0,sizeof(open));open.header.cmd_type=NPT_CMD_SHARED_OPEN_RES;open.header.cmd_flags=NPT_CMD_FLAG_REPLY;open.header.object_id=c.dev_id;open.header.cmd_size=sizeof(open);open.mint=alloc_id(&c);open.res_id=co.res_id;open.width=w;open.height=h;open.mips=1;open.array_size=1;open.format=NPT11_DXGI_B8G8R8A8_UNORM;open.samples=1;open.usage=NPT11_USAGE_DEFAULT;open.bind=NPT11_BIND_SHADER_RESOURCE|NPT11_BIND_RENDER_TARGET;open.misc=NPT11_MISC_SHARED|NPT11_MISC_LINEAR_EXPORT;memcpy(open.meta,meta,sizeof(meta));
    if(!ring_sync(&c,&open,sizeof(open),&rep,sizeof(rep))){printf("SHARED_OPEN_RES FAIL\n");goto done;}tex=open.mint;printf("SHARED_OPEN_RES OK id=%I64u\n",tex);
    if(!npt11_create_srv(&c,tex,&srv)){printf("SRV FAIL\n");goto done;}printf("SRV OK id=%I64u\n",srv);
    open.mint=alloc_id(&c);*(ULONGLONG*)(open.meta+24)=(ULONGLONG)(co.size/2+off);if(!ring_sync(&c,&open,sizeof(open),&rep,sizeof(rep)))goto done;tex2=open.mint;if(!npt11_create_srv(&c,tex2,&srv2))goto done;printf("SECOND SHARED SLOT offset=%lu id=%I64u\n",co.size/2+off,tex2);
    if(!npt11_create_tex2d(&c,w,h,NPT11_DXGI_B8G8R8A8_UNORM,NPT11_USAGE_STAGING,0,NPT11_CPU_ACCESS_READ,&stg))goto done;
    if(!npt11_create_tex2d(&c,w,h,NPT11_DXGI_B8G8R8A8_UNORM,NPT11_USAGE_DEFAULT,NPT11_BIND_RENDER_TARGET,0,&rt)||
       !npt11_create_rtv(&c,rt,&rtv)||!npt11_create_vs(&c,kVagVsPosUvCol,sizeof(kVagVsPosUvCol),&vs)||
       !npt11_create_ps(&c,kVagPsM2F0,sizeof(kVagPsM2F0),&ps)||
       !npt11_create_input_layout(&c,elems,3,kVagVsPosUvCol,sizeof(kVagVsPosUvCol),&il)||
       !npt11_create_buffer(&c,sizeof(quad),NPT11_USAGE_DEFAULT,NPT11_BIND_VERTEX_BUFFER,0,&vb)||
       !npt11_create_rs_state(&c,NPT11_FILL_SOLID,NPT11_CULL_NONE,0,1,0,&rs))goto done;
    memset(&sd,0,sizeof(sd));sd.addr_u=sd.addr_v=sd.addr_w=3;sd.max_aniso=1;sd.cmp_func=1;sd.max_lod=0;
    if(!npt11_create_sampler(&c,&sd,&samp)||!npt11_update_buffer_range(&c,vb,0,quad,sizeof(quad))||
       !npt11_om_set_rt(&c,rtv,0)||!npt11_rs_set_state(&c,rs)||!npt11_rs_set_viewport(&c,&vp)||
       !npt11_ia_set_il(&c,il)||!npt11_ia_set_vb(&c,0,vb,sizeof(quad[0]),0)||!npt11_ia_set_topology(&c,5)||
       !npt11_vs_set_shader(&c,vs)||!npt11_ps_set_shader(&c,ps)||!npt11_ps_set_srvs(&c,0,1,&srv)||
       !npt11_ps_set_samplers(&c,0,1,&samp))goto done;
    pixels=(unsigned char*)malloc(w*h*4);if(!pixels)goto done;
    for(frame=0;frame<16;++frame){
        DWORD a=0xff000000UL|((frame*17UL)&255UL)<<16|0x00008020UL;
        DWORD b=0xffa00000UL|((frame*13UL)&255UL)<<8|0x000000f0UL;
        for(y=0;y<h;++y)for(x=0;x<w;++x){((DWORD*)(uva+off+y*stride))[x]=((x^y)&1)?a:b;((DWORD*)(uva+co.size/2+off+y*stride))[x]=((x^y)&1)?b:a;}
        if(!npt11_ps_set_srvs(&c,0,1,(frame&1)?&srv2:&srv))break;
        full_barrier();
        if(!npt11_draw(&c,4,0)||!npt11_copy_resource(&c,stg,rt)||!npt11_flush(&c)||!npt11_map_read_tex2d(&c,stg,w,h,pixels,&pitch,FALSE)){printf("COPY/MAP FAIL frame=%lu\n",frame);break;}
        for(y=0;y<h;++y){for(x=0;x<w;++x)if(((DWORD*)pixels)[y*w+x]!=(((x^y^frame)&1)?a:b))break;if(x<w)break;}
        printf("FRAME %lu CPU-written shared bytes, GPU SRV sample readback pixel0=%08lx pixel1=%08lx %s\n",frame,((DWORD*)pixels)[0],((DWORD*)pixels)[1],y==h?"PASS":"FAIL");if(y!=h)break;
        ++pass;
    }
    ok=pass==16;printf("SHARED TEXTURE PROTO %lu/16 %s; no RESOURCE_UPDATE upload used\n",pass,ok?"PASS":"FAIL");
done:
    if(rs)npt11_release(&c,rs);if(samp)npt11_release(&c,samp);if(vb)npt11_release(&c,vb);if(il)npt11_release(&c,il);if(ps)npt11_release(&c,ps);if(vs)npt11_release(&c,vs);if(rtv)npt11_release(&c,rtv);if(rt)npt11_release(&c,rt);if(stg)npt11_release(&c,stg);if(srv2)npt11_release(&c,srv2);if(tex2)npt11_release(&c,tex2);if(srv)npt11_release(&c,srv);if(tex)npt11_release(&c,tex);if(templ)npt11_release(&c,templ);(void)npt11_flush_wait(&c,5000);
    if(co.res_id)npt11_destroy_scanout_blob(&c,co.res_id);if(rid)npt11_destroy_scanout_blob(&c,rid);free(pixels);npt11_close(&c);
    return ok?0:2;
}
